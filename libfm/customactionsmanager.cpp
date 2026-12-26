#include "customactionsmanager.h"
#include "processdialog.h"
#include <QMessageBox>
#include <QMenu>
#include <QTimer>
#include <QDebug>
#include "common.h"

/**
 * @brief Creates custom action manager
 * @param settings
 * @param actionList
 * @param parent
 */
CustomActionsManager::CustomActionsManager(QSettings* settings,
                                           QList<QAction*> *actionList,
                                           QObject *parent) : QObject(parent) {
  // Store pointers
  this->settingsPtr = settings;
  this->actionListPtr = actionList;

  // Create data
  this->actions = new QMultiHash<QString,QAction*>;
  this->menus = new QMultiHash<QString,QMenu*>;
  this->mapper = new QSignalMapper(this);
  connect(mapper, &QSignalMapper::mappedString,
          this, &CustomActionsManager::actionMapped);
}
//---------------------------------------------------------------------------

/**
 * @brief Removes all custom actions
 */
void CustomActionsManager::freeActions() {

  // Delete actions
  foreach (QAction *action, *actionListPtr) {
    if (actions->values().contains(action)) {
      actionListPtr->removeOne(action);
      delete action;
    }
  }

  // Delete entries from custom menus
  QList<QMenu*> temp = menus->values();
  foreach (QMenu* menu, temp) {
    delete menu;
  }

  // Clear lists
  actions->clear();
  menus->clear();
  emit actionsDeleted();
}
//---------------------------------------------------------------------------

/**
 * @brief Reads actions from QSettings
 */
void CustomActionsManager::readActions() {

    //qDebug() << "read actions";
  // Read keys
  settingsPtr->beginGroup("customActions");
  QStringList keys = settingsPtr->childKeys();

  // Read actions
  for (int i = 0; i < keys.count(); ++i) {

    // Add action key in reverse order
    keys.insert(i, keys.takeLast());

    // temp.at(0) - FileType
    // temp.at(1) - Text
    // temp.at(2) - Icon
    // temp.at(3) - Command
    QStringList temp(settingsPtr->value(keys.at(i)).toStringList());
    //qDebug() << "loaded custom action" << temp;
    if (temp.size() < 4) { continue; } // incomplete entry

    // Create new action and read it
    QAction *act = new QAction(QIcon::fromTheme(temp.at(2)), temp.at(1), this);
    mapper->setMapping(act, temp.at(3));
    connect(act, SIGNAL(triggered()), mapper, SLOT(map()));
    actionListPtr->append(act);

    // Parse types which are connected with current action
    QStringList types = temp.at(0).split(",");
    foreach (QString type, types) {
      QStringList children(temp.at(1).split(" / "));
      if (children.count() > 1) {
        QMenu* parent = nullptr;
        act->setText(children.at(1));
        foreach (QMenu *subMenu, menus->values(type)) {
          if (subMenu->title() == children.at(0)) {
            parent = subMenu;
          }
        }
        if (parent == nullptr) {
          parent = new QMenu(children.at(0));
          menus->insert(type, parent);
        }
        parent->addAction(act);
        actions->insert("null", act);
      } else {
        actions->insert(type, act);
      }
    }
  }
  settingsPtr->endGroup();
  emit actionsLoaded();
}
//---------------------------------------------------------------------------

/**
 * @brief Returns custom actions
 * @return actions
 */
QMultiHash<QString, QAction*>* CustomActionsManager::getActions() const {
  return actions;
}
//---------------------------------------------------------------------------

/**
 * @brief Returns custom menus
 * @return menus
 */
QMultiHash<QString, QMenu*>* CustomActionsManager::getMenus() const {
  return menus;
}
//---------------------------------------------------------------------------

/**
 * @brief Returns action list pointer
 * @return
 */
QList<QAction*>* CustomActionsManager::getActionList() const {
  return actionListPtr;
}
//---------------------------------------------------------------------------

/**
 * @brief Replaces the file codes in one word of a command: %n by the name,
 * %f by the names and %F by the paths of the selected files
 *
 * Every file becomes an argument of its own and is never split or changed,
 * whatever characters its name has. Text next to a code stays with the first
 * or the last file.
 */
static QStringList expandCodes(const QString &word, const QString &name,
                               const QStringList &names, const QStringList &paths) {
  QStringList result;
  QString current;
  bool onlyFiles = true; // a word that is only %f or %F, without files: nothing
  for (int i = 0; i < word.size(); ++i) {
    const QChar code = (word.at(i) == '%' && i + 1 < word.size()) ? word.at(i + 1) : QChar();
    if (code == 'n') {
      current += name;
      onlyFiles = false;
      ++i;
    } else if (code == 'f' || code == 'F') {
      const QStringList &files = (code == 'f') ? names : paths;
      for (int j = 0; j < files.size(); ++j) {
        if (j > 0) {
          result << current;
          current.clear();
        }
        current += files.at(j);
      }
      ++i;
    } else {
      current += word.at(i);
      onlyFiles = false;
    }
  }
  if (word.isEmpty() || !onlyFiles || !current.isEmpty()) { result << current; }
  return result;
}
//---------------------------------------------------------------------------

/**
 * @brief Executes action
 * @param cmd command; a backslash in its arguments stands for a space
 * @param path working folder
 * @param name name for %n
 * @param names names of the selected files, for %f
 * @param paths paths of the selected files, for %F
 */
void CustomActionsManager::execAction(const QString &cmd, const QString &path,
                                      const QString &name, const QStringList &names,
                                      const QStringList &paths) {

    //qDebug() << "custom action" << cmd << path;
  // Split the command first and insert the files afterwards: characters of
  // their names must not be taken for a part of the command
  QStringList temp;
  const QStringList words = cmd.split(" ");
  for (int i = 0; i < words.size(); ++i) {
    QString word = words.at(i);
    if (i > 0) { word.replace("\\", " "); }
    temp << expandCodes(word, name, names, paths);
  }

  // Retrieve executable name from splitted command, the rest is arguments
  QString exec = temp.isEmpty() ? QString() : temp.takeFirst();
  if (words.first().isEmpty() || exec.isEmpty() || exec == "|") { return; } // action without command

  // Create new custom process
  QProcess *p = new QProcess();
  p->setWorkingDirectory(path);
  //p->setProcessChannelMode(QProcess::MergedChannels);

  // Create process dialog
  if (settingsPtr->value("showActionOutput", true).toBool()) {
    new ProcessDialog(p, exec, qobject_cast<QWidget*>(parent()));
  }

  // Connect process
  connect(p, SIGNAL(finished(int)), this, SLOT(onActionFinished(int)));
  connect(p, &QProcess::errorOccurred,
          this, &CustomActionsManager::onActionError);

  // Execute process
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  if (exec.at(0) == '|') {
    exec.remove(0, 1);
    env.insert(APP, "1");
    p->setProcessEnvironment(env);
  }
  p->start(exec, temp);
}
//---------------------------------------------------------------------------

/**
 * @brief Displays error message
 * @param error
 */
void CustomActionsManager::onActionError(QProcess::ProcessError error) {
    Q_UNUSED(error)
  QProcess* process = qobject_cast<QProcess*>(sender());
  QMessageBox::warning(nullptr, "Error", process->errorString());
  onActionFinished(0);
}
//---------------------------------------------------------------------------

/**
 * @brief Triggered when action is finished
 * @param ret
 */
void CustomActionsManager::onActionFinished(int ret) {
    Q_UNUSED(ret)

  QProcess* process = qobject_cast<QProcess*>(sender());
  if (process->processEnvironment().contains(APP)) {
    QString output = process->readAllStandardError();
    if (!output.isEmpty()) {
      QMessageBox::warning(nullptr, tr("Error - Custom action"), output);
    }
    output = process->readAllStandardOutput();
    if (!output.isEmpty()) {
      QMessageBox::information(nullptr, tr("Output - Custom action"), output);
    }
  }

  // Updates file sizes
  QTimer::singleShot(100, this, SIGNAL(actionFinished()));
  process->deleteLater();
}

//---------------------------------------------------------------------------
