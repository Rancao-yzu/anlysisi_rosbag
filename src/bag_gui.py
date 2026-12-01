#!/usr/bin/env python3
"""ROS bag 转换工具（PyQt5 界面）。解析逻辑在 bag2csv.py 中。"""

import os
import sys
import time

from PyQt5.QtCore import Qt, QThread, pyqtSignal
from PyQt5.QtWidgets import (
    QApplication, QCheckBox, QFileDialog, QGridLayout, QGroupBox, QHBoxLayout,
    QLabel, QLineEdit, QListWidget, QMainWindow, QMessageBox, QPlainTextEdit,
    QProgressBar, QPushButton, QSpinBox, QTreeWidget, QTreeWidgetItem,
    QVBoxLayout, QWidget,
)

import bag2csv


class Worker(QThread):
    """后台线程：执行 task(progress_cb)，用信号把结果送回界面。"""

    done = pyqtSignal(object)
    failed = pyqtSignal(str)
    progress = pyqtSignal(int)

    def __init__(self, task, parent=None):
        super().__init__(parent)
        self.task = task

    def run(self):
        """执行任务。"""
        # QThread 由 Qt 在 C++ 层创建，不是 Python threading 线程；
        # 调试时需让 debugpy 识别当前线程，否则断点不会生效。
        debugpy = sys.modules.get("debugpy")
        if debugpy is not None and debugpy.is_client_connected():
            debugpy.debug_this_thread()
        try:
            self.done.emit(self.task(self.progress.emit))
        except BaseException as exc:
            self.failed.emit(str(exc))


class Window(QMainWindow):
    """主窗口。"""

    def __init__(self):
        super().__init__()
        self.setWindowTitle("ROS bag 转换工具")
        self.resize(1080, 720)
        self.busy = False
        self.auto_out = True
        self.topics = []
        self.topic_defs = {}
        self.worker = None
        self._build_ui()

    def _build_ui(self):
        """搭建界面。"""
        root = QWidget()
        self.setCentralWidget(root)
        layout = QHBoxLayout(root)
        layout.setSpacing(8)
        left = QVBoxLayout()
        left.setSpacing(8)
        right = QVBoxLayout()
        right.setSpacing(8)
        layout.addLayout(left, 1)
        layout.addLayout(right, 1)

        box1 = QGroupBox("1. bag 文件")
        row1 = QHBoxLayout(box1)
        self.bag_edit = QLineEdit()
        btn_browse = QPushButton("浏览...")
        self.btn_topics = QPushButton("读取 Topic")
        btn_browse.clicked.connect(self.choose_bag)
        self.btn_topics.clicked.connect(self.load_topics)
        row1.addWidget(QLabel("路径:"))
        row1.addWidget(self.bag_edit, 1)
        row1.addWidget(btn_browse)
        row1.addWidget(self.btn_topics)
        left.addWidget(box1)

        box2 = QGroupBox("2. 选择 topic")
        col2 = QVBoxLayout(box2)
        self.topic_list = QListWidget()
        self.topic_list.setMaximumHeight(110)
        self.topic_list.currentRowChanged.connect(self.on_topic_selected)
        self.topic_label = QLabel("已选: （尚未选择）")
        col2.addWidget(self.topic_list)
        col2.addWidget(self.topic_label)
        left.addWidget(box2)

        box3 = QGroupBox("3. 输出字段")
        col3 = QVBoxLayout(box3)
        row3 = QHBoxLayout()
        row3.addWidget(QLabel("勾选需要输出的字段:"))
        row3.addStretch(1)
        btn_all = QPushButton("全选")
        btn_all.clicked.connect(lambda: self.set_all_fields(Qt.Checked))
        btn_none = QPushButton("全不选")
        btn_none.clicked.connect(lambda: self.set_all_fields(Qt.Unchecked))
        row3.addWidget(btn_all)
        row3.addWidget(btn_none)
        self.field_tree = QTreeWidget()
        self.field_tree.setHeaderLabels(["字段", "类型"])
        self.field_tree.setColumnWidth(0, 240)
        self.field_tree.itemChanged.connect(self.on_field_item_changed)
        self._tree_updating = False
        col3.addLayout(row3)
        col3.addWidget(self.field_tree, 1)
        right.addWidget(box3, 1)

        box4 = QGroupBox("4. 输出")
        grid3 = QGridLayout(box4)
        self.max_spin = QSpinBox()
        self.max_spin.setRange(0, 1000000)
        self.max_spin.setSingleStep(50)
        self.out_edit = QLineEdit()
        self.out_edit.textEdited.connect(self.on_out_edited)
        btn_save = QPushButton("另存为...")
        btn_save.clicked.connect(self.choose_out)
        grid3.addWidget(QLabel("最多条数:"), 0, 0)
        grid3.addWidget(self.max_spin, 0, 1)
        grid3.addWidget(QLabel("(0 = 全部)"), 0, 2)
        grid3.addWidget(QLabel("输出文件:"), 1, 0)
        grid3.addWidget(self.out_edit, 1, 1, 1, 2)
        grid3.addWidget(btn_save, 1, 3)
        self.drop_box = QCheckBox("不输出中全为 0 / 空 的属性")
        self.drop_box.setChecked(True)
        grid3.addWidget(self.drop_box, 2, 0, 1, 4)
        left.addWidget(box4)

        box5 = QGroupBox("5. 转换 / 日志")
        col4 = QVBoxLayout(box5)
        row4 = QHBoxLayout()
        self.btn_convert = QPushButton("开始转换")
        self.btn_convert.clicked.connect(self.convert)
        self.progress = QProgressBar()
        self.progress.setRange(0, 100)
        self.status = QLabel("就绪")
        row4.addWidget(self.btn_convert)
        row4.addWidget(self.progress, 1)
        row4.addWidget(self.status)
        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        col4.addLayout(row4)
        col4.addWidget(self.log)
        left.addWidget(box5, 1)

    def log_line(self, text):
        """追加一行日志。"""
        self.log.appendPlainText("%s  %s" % (time.strftime("%H:%M:%S"), text))

    def set_busy(self, busy):
        """切换忙碌状态。"""
        self.busy = busy
        self.btn_convert.setEnabled(not busy)
        self.btn_topics.setEnabled(not busy)
        if busy:
            self.progress.setRange(0, 0)
        else:
            self.progress.setRange(0, 100)

    def run_worker(self, task, on_done):
        """后台执行 task(progress_cb)，完成后调用 on_done。"""
        self.set_busy(True)
        self.worker = Worker(task, self)
        self.worker.done.connect(on_done)
        self.worker.progress.connect(lambda n: self.status.setText("已解析 %d 条 ..." % n))
        self.worker.failed.connect(self.on_error)
        self.worker.finished.connect(lambda: self.set_busy(False))
        self.worker.start()

    def choose_bag(self):
        """选择 bag 文件，默认打开 ~/.ros 目录。"""
        start_dir = os.path.expanduser("~/.ros")
        if not os.path.isdir(start_dir):
            start_dir = os.path.expanduser("~")
        path, _ = QFileDialog.getOpenFileName(
            self, "选择 bag 文件", start_dir, "ROS bag (*.bag);;所有文件 (*)")
        if path:
            self.bag_edit.setText(path)
            self.load_topics()

    def load_topics(self):
        """读取 bag 中的 topic 列表。"""
        bag = self.bag_edit.text().strip()
        if not os.path.isfile(bag):
            QMessageBox.warning(self, "提示", "请先选择有效的 bag 文件")
            return
        self.status.setText("读取 topic ...")
        self.log_line("读取连接记录 ...")
        self.run_worker(lambda _cb: bag2csv.scan_topics(bag), self.on_topics)

    def on_topics(self, topic_defs):
        """填充 topic 列表，并缓存每个 topic 的消息定义。"""
        self.topic_defs = topic_defs
        self.topics = sorted((topic, value[0]) for topic, value in topic_defs.items())
        self.topic_list.clear()
        for topic, msg_type in self.topics:
            self.topic_list.addItem("%s  (%s)" % (topic, msg_type))
        self.status.setText("共 %d 个 topic" % len(self.topics))
        self.log_line("读到 %d 个 topic" % len(self.topics))
        if self.topics:
            self.topic_list.setCurrentRow(0)
        else:
            self.topic_label.setText("已选: （尚未选择）")
            self.field_tree.clear()

    def current_topic(self):
        """返回当前选中的 topic。"""
        row = self.topic_list.currentRow()
        return self.topics[row][0] if 0 <= row < len(self.topics) else ""

    def on_topic_selected(self, row):
        """选中 topic 后更新显示与默认输出路径。"""
        if 0 <= row < len(self.topics):
            topic, msg_type = self.topics[row]
            self.topic_label.setText("已选: %s" % topic)
            self.log_line("选中 %s (%s)" % (topic, msg_type))
            self.show_structure(topic, msg_type)
            self.refresh_out()

    def show_structure(self, topic, msg_type):
        """按消息定义填充字段选择树，默认全部勾选。"""
        self.field_tree.clear()
        entry = self.topic_defs.get(topic)
        if not entry:
            return
        try:
            defs = bag2csv.parse_message_definition(msg_type, entry[1])
            nodes = bag2csv.build_field_tree(defs, msg_type)
        except ValueError as exc:
            self.log_line("结构解析失败: %s" % exc)
            return
        self._tree_updating = True
        for node in nodes:
            self.add_field_item(self.field_tree.invisibleRootItem(), node)
        self.field_tree.expandAll()
        self._tree_updating = False
        self.log_line("数据结构 %s，%d 个字段" % (msg_type, len(nodes)))

    def add_field_item(self, parent, node):
        """递归添加字段节点；有子字段的节点参与三态勾选。"""
        item = QTreeWidgetItem([node["name"], node["decl"]])
        flags = Qt.ItemIsEnabled | Qt.ItemIsUserCheckable
        if node["children"] is not None:
            flags |= Qt.ItemIsAutoTristate
        item.setFlags(flags)
        item.setCheckState(0, Qt.Checked)
        item.setData(0, Qt.UserRole, node["name"])
        parent.addChild(item)
        for child in node["children"] or []:
            self.add_field_item(item, child)

    def on_field_item_changed(self, item, _column):
        """父节点勾选变化时同步到所有子字段。"""
        state = item.checkState(0)
        # 子节点变化导致父节点自动变为“部分选中”，此时不能再往下传播
        if self._tree_updating or state == Qt.PartiallyChecked:
            return
        self._tree_updating = True
        for i in range(item.childCount()):
            self.set_subtree_check(item.child(i), state)
        self._tree_updating = False

    def set_subtree_check(self, item, state):
        """递归设置子字段勾选状态。"""
        item.setCheckState(0, state)
        for i in range(item.childCount()):
            self.set_subtree_check(item.child(i), state)

    def set_all_fields(self, state):
        """全选 / 全不选所有输出字段。"""
        self._tree_updating = True
        for i in range(self.field_tree.topLevelItemCount()):
            self.set_subtree_check(self.field_tree.topLevelItem(i), state)
        self._tree_updating = False

    def selected_fields(self):
        """收集勾选的字段路径；结构树为空时返回 None 表示全部输出。"""
        if self.field_tree.topLevelItemCount() == 0:
            return None
        paths = set()

        def walk(item, prefix):
            name = item.data(0, Qt.UserRole)
            path = "%s.%s" % (prefix, name) if prefix else name
            if item.childCount() == 0:
                if item.checkState(0) == Qt.Checked:
                    paths.add(path)
            else:
                for i in range(item.childCount()):
                    walk(item.child(i), path)

        root = self.field_tree.invisibleRootItem()
        for i in range(root.childCount()):
            walk(root.child(i), "")
        return paths

    def refresh_out(self):
        """自动生成输出路径（用户手动改过则不再覆盖）。"""
        if not self.auto_out:
            return
        topic = self.current_topic()
        if not topic:
            self.out_edit.clear()
            return
        bag = self.bag_edit.text().strip()
        bag_name = os.path.splitext(os.path.basename(bag))[0] if bag else ""
        topic_name = topic.strip("/").split("/")[-1]
        # 默认文件名 = bag 文件名 + topic 最后一段
        name = "_".join(part for part in (bag_name, topic_name) if part)
        base = os.path.dirname(os.path.abspath(bag)) if bag else os.getcwd()
        self.out_edit.setText(os.path.join(base, "%s.csv" % name))

    def on_out_edited(self, _text):
        """用户手动改路径后停止自动生成。"""
        self.auto_out = False

    def choose_out(self):
        """选择输出文件。"""
        path, _ = QFileDialog.getSaveFileName(
            self, "保存为", self.out_edit.text() or "output.csv", "CSV 文件 (*.csv)")
        if path:
            self.auto_out = False
            self.out_edit.setText(path)

    def convert(self):
        """执行转换。"""
        bag = self.bag_edit.text().strip()
        topic = self.current_topic()
        out = self.out_edit.text().strip()
        if not os.path.isfile(bag):
            QMessageBox.warning(self, "提示", "请先选择有效的 bag 文件")
            return
        if not topic:
            QMessageBox.warning(self, "提示", "请先选择一个 topic")
            return
        if not out:
            QMessageBox.warning(self, "提示", "请填写输出文件路径")
            return
        selected = self.selected_fields()
        if selected is not None and not selected:
            QMessageBox.warning(self, "提示", "请至少勾选一个输出字段")
            return

        limit = self.max_spin.value()
        drop = self.drop_box.isChecked()
        self.status.setText("转换中 ...")
        self.log_line("转换 %s -> %s（选中 %s 列）" % (
            topic, out, "全部" if selected is None else len(selected)))
        self.run_worker(
            lambda cb: bag2csv.dump_topic(
                bag, topic, out, max_msgs=limit, drop_blank=drop,
                on_progress=cb, selected=selected),
            self.on_converted)

    def on_converted(self, stats):
        """展示转换结果。"""
        self.progress.setRange(0, 100)
        self.progress.setValue(100)
        self.status.setText("完成: %d 条" % stats["messages"])
        self.log_line("完成 %s" % stats["out_path"])
        self.log_line("类型 %s，%d 条，%d 列（过滤 %d 列），对齐 %s" % (
            stats["type"], stats["messages"], stats["columns"], stats["dropped"],
            "OK" if stats["misaligned"] == 0 else "%d 条不匹配" % stats["misaligned"]))

    def on_error(self, message):
        """展示错误。"""
        self.status.setText("失败")
        self.log_line("错误: %s" % message)
        QMessageBox.critical(self, "转换失败", message)

    def closeEvent(self, event):
        """转换进行中禁止关闭。"""
        if self.worker and self.worker.isRunning():
            QMessageBox.warning(self, "提示", "转换进行中，请等待完成")
            event.ignore()
        else:
            event.accept()


def main():
    """程序入口。"""
    app = QApplication(sys.argv)
    window = Window()
    window.show()
    sys.exit(app.exec_())


if __name__ == "__main__":
    main()
