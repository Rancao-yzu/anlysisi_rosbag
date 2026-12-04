#pragma once

#include <QMainWindow>
#include <QPointer>
#include <QThread>
#include <QVariant>

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/message.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;

/// 后台线程：执行 task(progress_cb)，用信号把结果送回界面。
class Worker : public QThread {
  Q_OBJECT

 public:
  using Task = std::function<QVariant(const std::function<void(int)>&)>;

  explicit Worker(Task task, QObject* parent = nullptr);
  void run() override;

 signals:
  void done(const QVariant& result);
  void failed(const QString& message);
  void progress(int count);

 private:
  Task task_;
};

class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  MainWindow();

 protected:
  void closeEvent(QCloseEvent* event) override;

 private:
  void buildUi();
  void logLine(const QString& text);
  void setBusy(bool busy);
  void runWorker(Worker::Task task, const std::function<void(const QVariant&)>& onDone);

  void chooseBag();
  void loadTopics();
  void onTopics(const QVariantHash& topicDefs);
  QString currentTopic() const;
  void onTopicSelected(int row);
  void showStructure(const QString& topic, const QString& type);
  void addFieldItem(QTreeWidgetItem* parent, const bag::FieldNode& node);
  void onFieldItemChanged(QTreeWidgetItem* item, int column);
  void setSubtreeCheck(QTreeWidgetItem* item, Qt::CheckState state);
  void setAllFields(Qt::CheckState state);
  bool selectedFields(std::set<std::string>& out) const;
  void refreshOut();
  void onOutEdited();
  void chooseOut();
  void convert();
  void onConverted(const QVariantMap& stats);
  void onError(const QString& message);

  bool busy_ = false;        // 是否有后台任务在跑
  bool autoOut_ = true;      // 输出路径是否仍自动跟随 bag/topic
  bool treeUpdating_ = false;  // 程序批量改勾选状态时，忽略 itemChanged 回调
  std::vector<std::pair<QString, QString>> topics_;  // (topic, 消息类型)
  QVariantHash topicDefs_;                           // topic -> [类型, 定义]
  QPointer<Worker> worker_;  // 当前后台线程

  QLineEdit* bagEdit_ = nullptr;
  QPushButton* btnTopics_ = nullptr;
  QListWidget* topicList_ = nullptr;
  QLabel* topicLabel_ = nullptr;
  QTreeWidget* fieldTree_ = nullptr;
  QSpinBox* maxSpin_ = nullptr;
  QLineEdit* outEdit_ = nullptr;
  QCheckBox* dropBox_ = nullptr;
  QPushButton* btnConvert_ = nullptr;
  QProgressBar* progress_ = nullptr;
  QLabel* status_ = nullptr;
  QPlainTextEdit* log_ = nullptr;
};
