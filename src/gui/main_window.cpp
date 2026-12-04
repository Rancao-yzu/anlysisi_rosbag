// 主窗口实现。界面分左右两列：
//   左列：1. bag 文件 → 2. 选择 topic → 4. 输出 → 5. 转换 / 日志
//   右列：3. 输出字段（字段勾选树，占满整个右侧高度）
//
// 线程模型：解析 bag 可能很慢，所有耗时操作都放进 Worker（QThread）里跑，
// 结果通过信号回到界面线程。Worker 里的 lambda 因此不能直接碰控件，
// 只能通过回调发进度、出错则由信号转成 onError。

#include "gui/main_window.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QTime>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <stdexcept>

#include "core/bag2csv.h"

Worker::Worker(Task task, QObject* parent) : QThread(parent), task_(std::move(task)) {}

void Worker::run() {
  // 在子线程里执行任务；异常不能穿过线程边界，统一转成 failed 信号
  try {
    QVariant result = task_([this](int count) { emit progress(count); });
    emit done(result);
  } catch (const std::exception& error) {
    emit failed(QString::fromUtf8(error.what()));
  } catch (...) {
    emit failed(QStringLiteral("未知错误"));
  }
}

MainWindow::MainWindow() {
  setWindowTitle(QStringLiteral("ROS bag 转换工具"));
  resize(1080, 720);
  buildUi();
}

void MainWindow::buildUi() {
  auto* root = new QWidget();
  setCentralWidget(root);
  // 外层左右分栏，两列等宽
  auto* layout = new QHBoxLayout(root);
  layout->setSpacing(8);
  auto* left = new QVBoxLayout();
  left->setSpacing(8);
  auto* right = new QVBoxLayout();
  right->setSpacing(8);
  layout->addLayout(left, 1);
  layout->addLayout(right, 1);

  auto* box1 = new QGroupBox(QStringLiteral("1. bag 文件"));
  auto* row1 = new QHBoxLayout(box1);
  bagEdit_ = new QLineEdit();
  auto* btnBrowse = new QPushButton(QStringLiteral("浏览..."));
  btnTopics_ = new QPushButton(QStringLiteral("读取 Topic"));
  connect(btnBrowse, &QPushButton::clicked, this, &MainWindow::chooseBag);
  connect(btnTopics_, &QPushButton::clicked, this, &MainWindow::loadTopics);
  row1->addWidget(new QLabel(QStringLiteral("路径:")));
  row1->addWidget(bagEdit_, 1);
  row1->addWidget(btnBrowse);
  row1->addWidget(btnTopics_);
  left->addWidget(box1);

  auto* box2 = new QGroupBox(QStringLiteral("2. 选择 topic"));
  auto* col2 = new QVBoxLayout(box2);
  topicList_ = new QListWidget();
  topicList_->setMaximumHeight(110);
  connect(topicList_, &QListWidget::currentRowChanged, this, &MainWindow::onTopicSelected);
  topicLabel_ = new QLabel(QStringLiteral("已选: （尚未选择）"));
  col2->addWidget(topicList_);
  col2->addWidget(topicLabel_);
  left->addWidget(box2);

  auto* box3 = new QGroupBox(QStringLiteral("3. 输出字段"));
  auto* col3 = new QVBoxLayout(box3);
  auto* row3 = new QHBoxLayout();
  row3->addWidget(new QLabel(QStringLiteral("勾选需要输出的字段:")));
  row3->addStretch(1);
  auto* btnAll = new QPushButton(QStringLiteral("全选"));
  auto* btnNone = new QPushButton(QStringLiteral("全不选"));
  connect(btnAll, &QPushButton::clicked, this, [this]() { setAllFields(Qt::Checked); });
  connect(btnNone, &QPushButton::clicked, this, [this]() { setAllFields(Qt::Unchecked); });
  row3->addWidget(btnAll);
  row3->addWidget(btnNone);
  fieldTree_ = new QTreeWidget();
  fieldTree_->setHeaderLabels({QStringLiteral("字段"), QStringLiteral("类型")});
  fieldTree_->setColumnWidth(0, 240);
  connect(fieldTree_, &QTreeWidget::itemChanged, this, &MainWindow::onFieldItemChanged);
  col3->addLayout(row3);
  col3->addWidget(fieldTree_, 1);
  right->addWidget(box3, 1);

  auto* box4 = new QGroupBox(QStringLiteral("4. 输出"));
  auto* grid4 = new QGridLayout(box4);
  maxSpin_ = new QSpinBox();
  maxSpin_->setRange(0, 1000000);
  maxSpin_->setSingleStep(50);
  outEdit_ = new QLineEdit();
  connect(outEdit_, &QLineEdit::textEdited, this, &MainWindow::onOutEdited);
  auto* btnSave = new QPushButton(QStringLiteral("另存为..."));
  connect(btnSave, &QPushButton::clicked, this, &MainWindow::chooseOut);
  grid4->addWidget(new QLabel(QStringLiteral("最多条数:")), 0, 0);
  grid4->addWidget(maxSpin_, 0, 1);
  grid4->addWidget(new QLabel(QStringLiteral("(0 = 全部)")), 0, 2);
  grid4->addWidget(new QLabel(QStringLiteral("输出文件:")), 1, 0);
  grid4->addWidget(outEdit_, 1, 1, 1, 2);
  grid4->addWidget(btnSave, 1, 3);
  dropBox_ = new QCheckBox(QStringLiteral("不输出中全为 0 / 空 的属性"));
  dropBox_->setChecked(true);
  grid4->addWidget(dropBox_, 2, 0, 1, 4);
  left->addWidget(box4);

  auto* box5 = new QGroupBox(QStringLiteral("5. 转换 / 日志"));
  auto* col5 = new QVBoxLayout(box5);
  auto* row5 = new QHBoxLayout();
  btnConvert_ = new QPushButton(QStringLiteral("开始转换"));
  connect(btnConvert_, &QPushButton::clicked, this, &MainWindow::convert);
  progress_ = new QProgressBar();
  progress_->setRange(0, 100);
  status_ = new QLabel(QStringLiteral("就绪"));
  row5->addWidget(btnConvert_);
  row5->addWidget(progress_, 1);
  row5->addWidget(status_);
  log_ = new QPlainTextEdit();
  log_->setReadOnly(true);
  col5->addLayout(row5);
  col5->addWidget(log_);
  left->addWidget(box5, 1);
}

void MainWindow::logLine(const QString& text) {
  log_->appendPlainText(QStringLiteral("%1  %2").arg(QTime::currentTime().toString("HH:mm:ss"), text));
}

void MainWindow::setBusy(bool busy) {
  busy_ = busy;
  // 忙碌时禁用按钮，并把进度条切成“不确定”样式（0,0 表示来回滚动）
  btnConvert_->setEnabled(!busy);
  btnTopics_->setEnabled(!busy);
  if (busy) {
    progress_->setRange(0, 0);
  } else {
    progress_->setRange(0, 100);
  }
}

/// 启动后台线程。task 在子线程执行，onDone 在界面线程被调用。
void MainWindow::runWorker(Worker::Task task, const std::function<void(const QVariant&)>& onDone) {
  setBusy(true);
  worker_ = new Worker(std::move(task), this);
  Worker* worker = worker_;
  connect(worker, &Worker::done, this, [onDone](const QVariant& result) { onDone(result); });
  connect(worker, &Worker::progress, this,
          [this](int count) { status_->setText(QStringLiteral("已解析 %1 条 ...").arg(count)); });
  connect(worker, &Worker::failed, this, &MainWindow::onError);
  connect(worker, &Worker::finished, worker, &QObject::deleteLater);
  connect(worker, &Worker::finished, this, [this]() { setBusy(false); });
  worker->start();
}

void MainWindow::chooseBag() {
  QString startDir = QDir::homePath() + QStringLiteral("/.ros");
  if (!QDir(startDir).exists()) {
    startDir = QDir::homePath();
  }
  QString path = QFileDialog::getOpenFileName(
      this, QStringLiteral("选择 bag 文件"), startDir,
      QStringLiteral("ROS bag (*.bag);;所有文件 (*)"));
  if (!path.isEmpty()) {
    bagEdit_->setText(path);
    loadTopics();
  }
}

/// 读取 topic 列表（在后台线程扫连接记录），结果存成 {topic: [类型, 定义字节]}。
void MainWindow::loadTopics() {
  const QString bag = bagEdit_->text().trimmed();
  if (!QFileInfo(bag).isFile()) {
    QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请先选择有效的 bag 文件"));
    return;
  }
  status_->setText(QStringLiteral("读取 topic ..."));
  logLine(QStringLiteral("读取连接记录 ..."));
  const std::string path = bag.toStdString();
  runWorker(
      [path](const std::function<void(int)>&) -> QVariant {
        QVariantHash out;
        for (const auto& topic : bag::scanTopics(path)) {
          QVariantList entry;
          entry << QString::fromStdString(topic.second.type);
          entry << QByteArray(topic.second.definition.data(),
                              static_cast<int>(topic.second.definition.size()));
          out.insert(QString::fromStdString(topic.first), entry);
        }
        return out;
      },
      [this](const QVariant& result) { onTopics(result.toHash()); });
}

void MainWindow::onTopics(const QVariantHash& topicDefs) {
  topicDefs_ = topicDefs;
  topics_.clear();
  for (auto it = topicDefs.constBegin(); it != topicDefs.constEnd(); ++it) {
    topics_.emplace_back(it.key(), it.value().toList().value(0).toString());
  }
  std::sort(topics_.begin(), topics_.end());
  topicList_->clear();
  for (const auto& topic : topics_) {
    topicList_->addItem(QStringLiteral("%1  (%2)").arg(topic.first, topic.second));
  }
  status_->setText(QStringLiteral("共 %1 个 topic").arg(topics_.size()));
  logLine(QStringLiteral("读到 %1 个 topic").arg(topics_.size()));
  if (!topics_.empty()) {
    topicList_->setCurrentRow(0);
  } else {
    topicLabel_->setText(QStringLiteral("已选: （尚未选择）"));
    fieldTree_->clear();
  }
}

QString MainWindow::currentTopic() const {
  int row = topicList_->currentRow();
  if (row < 0 || static_cast<size_t>(row) >= topics_.size()) {
    return QString();
  }
  return topics_[row].first;
}

void MainWindow::onTopicSelected(int row) {
  if (row < 0 || static_cast<size_t>(row) >= topics_.size()) {
    return;
  }
  const QString& topic = topics_[row].first;
  const QString& type = topics_[row].second;
  topicLabel_->setText(QStringLiteral("已选: %1").arg(topic));
  logLine(QStringLiteral("选中 %1 (%2)").arg(topic, type));
  showStructure(topic, type);
  refreshOut();
}

/// 用消息定义把字段树填满，默认全部勾选。
void MainWindow::showStructure(const QString& topic, const QString& type) {
  fieldTree_->clear();
  auto it = topicDefs_.constFind(topic);
  if (it == topicDefs_.constEnd()) {
    return;
  }
  const QByteArray definition = it.value().toList().value(1).toByteArray();
  try {
    bag::DefinitionMap defs = bag::parseMessageDefinition(
        type.toStdString(), std::string(definition.constData(), definition.size()));
    std::vector<bag::FieldNode> nodes = bag::buildFieldTree(defs, type.toStdString());
    treeUpdating_ = true;
    for (const auto& node : nodes) {
      addFieldItem(fieldTree_->invisibleRootItem(), node);
    }
    fieldTree_->expandAll();
    treeUpdating_ = false;
    logLine(QStringLiteral("数据结构 %1，%2 个字段").arg(type).arg(nodes.size()));
  } catch (const std::exception& error) {
    treeUpdating_ = false;
    logLine(QStringLiteral("结构解析失败: %1").arg(QString::fromUtf8(error.what())));
  }
}

void MainWindow::addFieldItem(QTreeWidgetItem* parent, const bag::FieldNode& node) {
  auto* item = new QTreeWidgetItem(parent);
  item->setText(0, QString::fromStdString(node.name));
  item->setText(1, QString::fromStdString(node.decl));
  // 有子字段的节点加 AutoTristate：子项全选/全不选时自动变勾选/不勾选，
  // 部分选中时自动显示横杠。
  Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsUserCheckable;
  if (node.hasChildren) {
    flags |= Qt::ItemIsAutoTristate;
  }
  item->setFlags(flags);
  item->setCheckState(0, Qt::Checked);
  item->setData(0, Qt::UserRole, QString::fromStdString(node.name));
  for (const auto& child : node.children) {
    addFieldItem(item, child);
  }
}

void MainWindow::onFieldItemChanged(QTreeWidgetItem* item, int) {
  const Qt::CheckState state = item->checkState(0);
  // 子节点变化导致父节点自动变为“部分选中”，此时不能再往下传播
  if (treeUpdating_ || state == Qt::PartiallyChecked) {
    return;
  }
  treeUpdating_ = true;
  for (int i = 0; i < item->childCount(); ++i) {
    setSubtreeCheck(item->child(i), state);
  }
  treeUpdating_ = false;
}

void MainWindow::setSubtreeCheck(QTreeWidgetItem* item, Qt::CheckState state) {
  item->setCheckState(0, state);
  for (int i = 0; i < item->childCount(); ++i) {
    setSubtreeCheck(item->child(i), state);
  }
}

void MainWindow::setAllFields(Qt::CheckState state) {
  treeUpdating_ = true;
  for (int i = 0; i < fieldTree_->topLevelItemCount(); ++i) {
    setSubtreeCheck(fieldTree_->topLevelItem(i), state);
  }
  treeUpdating_ = false;
}

/// 收集勾选字段的路径（如 "header.stamp.secs"）。
/// 返回 false 表示字段树为空（此时按“全部输出”处理）。
bool MainWindow::selectedFields(std::set<std::string>& out) const {
  if (fieldTree_->topLevelItemCount() == 0) {
    return false;
  }

  std::function<void(QTreeWidgetItem*, const QString&)> walk =
      [&](QTreeWidgetItem* item, const QString& prefix) {
        const QString name = item->data(0, Qt::UserRole).toString();
        const QString path = prefix.isEmpty() ? name : prefix + QStringLiteral(".") + name;
        if (item->childCount() == 0) {
          if (item->checkState(0) == Qt::Checked) {
            out.insert(path.toStdString());
          }
        } else {
          for (int i = 0; i < item->childCount(); ++i) {
            walk(item->child(i), path);
          }
        }
      };

  QTreeWidgetItem* root = fieldTree_->invisibleRootItem();
  for (int i = 0; i < root->childCount(); ++i) {
    walk(root->child(i), QString());
  }
  return true;
}

/// 自动生成默认输出路径：<bag 所在目录>/<bag 名>_<topic 最后一段>.csv。
/// 用户手动改过路径后（autoOut_=false）就不再覆盖。
void MainWindow::refreshOut() {
  if (!autoOut_) {
    return;
  }
  const QString topic = currentTopic();
  if (topic.isEmpty()) {
    outEdit_->clear();
    return;
  }
  const QString bag = bagEdit_->text().trimmed();
  const QString bagName = bag.isEmpty() ? QString() : QFileInfo(bag).completeBaseName();
  const QString topicName = topic.split(QLatin1Char('/'), QString::SkipEmptyParts).value(-1);
  QStringList parts;
  if (!bagName.isEmpty()) {
    parts << bagName;
  }
  if (!topicName.isEmpty()) {
    parts << topicName;
  }
  const QString base = bag.isEmpty() ? QDir::currentPath() : QFileInfo(bag).absolutePath();
  outEdit_->setText(base + QLatin1Char('/') + parts.join(QLatin1Char('_')) + QStringLiteral(".csv"));
}

void MainWindow::onOutEdited() {
  autoOut_ = false;
}

void MainWindow::chooseOut() {
  QString path = QFileDialog::getSaveFileName(
      this, QStringLiteral("保存为"),
      outEdit_->text().isEmpty() ? QStringLiteral("output.csv") : outEdit_->text(),
      QStringLiteral("CSV 文件 (*.csv)"));
  if (!path.isEmpty()) {
    autoOut_ = false;
    outEdit_->setText(path);
  }
}

/// 校验参数后启动后台转换。
void MainWindow::convert() {
  const QString bag = bagEdit_->text().trimmed();
  const QString topic = currentTopic();
  const QString out = outEdit_->text().trimmed();
  if (!QFileInfo(bag).isFile()) {
    QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请先选择有效的 bag 文件"));
    return;
  }
  if (topic.isEmpty()) {
    QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请先选择一个 topic"));
    return;
  }
  if (out.isEmpty()) {
    QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请填写输出文件路径"));
    return;
  }
  auto selected = std::make_shared<std::set<std::string>>();
  const bool all = !selectedFields(*selected);
  if (!all && selected->empty()) {
    QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("请至少勾选一个输出字段"));
    return;
  }

  const long long limit = maxSpin_->value();
  const bool drop = dropBox_->isChecked();
  status_->setText(QStringLiteral("转换中 ..."));
  logLine(QStringLiteral("转换 %1 -> %2（选中 %3 列）")
              .arg(topic, out, all ? QStringLiteral("全部")
                                   : QString::number(selected->size())));
  const std::string bagPath = bag.toStdString();
  const std::string topicName = topic.toStdString();
  const std::string outPath = out.toStdString();
  runWorker(
      [bagPath, topicName, outPath, limit, drop, selected, all](
          const std::function<void(int)>& progress) -> QVariant {
        bag::ConvertStats stats = bag::dumpTopic(
            bagPath, topicName, outPath, limit, drop, all ? nullptr : selected.get(),
            [&progress](long long count) { progress(static_cast<int>(count)); });
        QVariantMap map;
        map.insert(QStringLiteral("topic"), QString::fromStdString(stats.topic));
        map.insert(QStringLiteral("type"), QString::fromStdString(stats.type));
        map.insert(QStringLiteral("messages"), QVariant::fromValue(stats.messages));
        map.insert(QStringLiteral("columns"), QVariant::fromValue(stats.columns));
        map.insert(QStringLiteral("dropped"), QVariant::fromValue(stats.dropped));
        map.insert(QStringLiteral("misaligned"), QVariant::fromValue(stats.misaligned));
        map.insert(QStringLiteral("out_path"), QString::fromStdString(stats.outPath));
        map.insert(QStringLiteral("first_time"), stats.firstTime);
        map.insert(QStringLiteral("last_time"), stats.lastTime);
        return map;
      },
      [this](const QVariant& result) { onConverted(result.toMap()); });
}

void MainWindow::onConverted(const QVariantMap& stats) {
  progress_->setRange(0, 100);
  progress_->setValue(100);
  status_->setText(QStringLiteral("完成: %1 条").arg(stats.value(QStringLiteral("messages")).toLongLong()));
  logLine(QStringLiteral("完成 %1").arg(stats.value(QStringLiteral("out_path")).toString()));
  const long long misaligned = stats.value(QStringLiteral("misaligned")).toLongLong();
  logLine(QStringLiteral("类型 %1，%2 条，%3 列（过滤 %4 列），对齐 %5")
              .arg(stats.value(QStringLiteral("type")).toString())
              .arg(stats.value(QStringLiteral("messages")).toLongLong())
              .arg(stats.value(QStringLiteral("columns")).toLongLong())
              .arg(stats.value(QStringLiteral("dropped")).toLongLong())
              .arg(misaligned == 0 ? QStringLiteral("OK")
                                   : QStringLiteral("%1 条不匹配").arg(misaligned)));
}

void MainWindow::onError(const QString& message) {
  status_->setText(QStringLiteral("失败"));
  logLine(QStringLiteral("错误: %1").arg(message));
  QMessageBox::critical(this, QStringLiteral("转换失败"), message);
}

void MainWindow::closeEvent(QCloseEvent* event) {
  if (worker_ && worker_->isRunning()) {
    QMessageBox::warning(this, QStringLiteral("提示"), QStringLiteral("转换进行中，请等待完成"));
    event->ignore();
  } else {
    event->accept();
  }
}
