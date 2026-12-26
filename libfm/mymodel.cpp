/****************************************************************************
* This file is part of qtFM, a simple, fast file manager.
* Copyright (C) 2010,2011,2012 Wittfella
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>
*
* Contact e-mail: wittfella@qtfm.org
*
****************************************************************************/

#include "mymodel.h"
#include "emblemicon.h"
#include <sys/inotify.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <QApplication>
#include <QMessageBox>
#include <QtConcurrent/QtConcurrent>
#include "fileutils.h"

#ifdef WITH_MAGICK
#include <Magick++.h>
#endif

#ifdef WITH_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavdevice/avdevice.h>
#include <libswscale/swscale.h>
}
#endif

/**
 * @brief Creates file system model
 * @param realMime
 * @param mimeUtils
 */
myModel::myModel(bool realMime, MimeUtils *mimeUtils, QObject *parent)
    : QAbstractItemModel(parent) {

  fileColors = Common::readSetting("fileColor").toBool();

#ifdef WITH_MAGICK
    Magick::InitializeMagick(nullptr);
#endif
#ifdef WITH_FFMPEG
#if (LIBAVFORMAT_VERSION_INT < AV_VERSION_INT(58,9,100))
    av_register_all();
#endif
    avdevice_register_all();
#if (LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 9, 100))
    avcodec_register_all();
#endif
    avformat_network_init();
#ifdef QT_NO_DEBUG
    av_log_set_level(AV_LOG_QUIET);
#endif
#endif

  // Stores mime utils
  mimeUtilsPtr = mimeUtils;

  // Initialization
  mimeGeneric = new QHash<QString,QString>;
  mimeGlob = new QHash<QString,QString>;
  mimeIcons = new QHash<QString,QIcon>;
  folderIcons = new QHash<QString,QIcon>;
  thumbs = new QHash<QString,QByteArray>;
  icons = new QCache<QString,QIcon>;
  icons->setMaxCost(500);

  // Loads cached mime icons
  QFile fileIcons(QString("%1/file.cache").arg(Common::configDir()));
  if (fileIcons.open(QIODevice::ReadOnly)) {
      QDataStream out(&fileIcons);
      out >> *mimeIcons;
      fileIcons.close();
  }

  // Loads folder cache
  fileIcons.setFileName(QString("%1/folder.cache").arg(Common::configDir()));
  if (fileIcons.open(QIODevice::ReadOnly)) {
      QDataStream out(&fileIcons);
      out.setDevice(&fileIcons);
      out >> *folderIcons;
      fileIcons.close();
  }

  // Create root item
  rootItem = new myModelItem(QFileInfo("/"), new myModelItem(QFileInfo(), nullptr));
  currentRootPath = "/";
  QDir root("/");
  QFileInfoList drives = root.entryInfoList( QDir::AllEntries | QDir::Files
                                            | QDir::Hidden | QDir::System
                                            | QDir::NoDotAndDotDot);

  // Create item per each drive
  foreach (QFileInfo drive, drives) {
    new myModelItem(drive, rootItem);
  }

  rootItem->walked = true;
  rootItem = rootItem->parent();

  iconFactory = new QFileIconProvider();

  inotifyFD = inotify_init();
  notifier = new QSocketNotifier(inotifyFD, QSocketNotifier::Read, this);
  connect(notifier, SIGNAL(activated(int)), this, SLOT(notifyChange()));
  connect(&eventTimer,SIGNAL(timeout()),this,SLOT(eventTimeout()));

  realMimeTypes = realMime;
}
//---------------------------------------------------------------------------

/**
 * @brief Deletes model of file system
 */
myModel::~myModel() {
  // the thumbnail workers use this object
  thumbsStop = true;
  foreach (QFuture<void> worker, thumbsWorkers) { worker.waitForFinished(); }

  delete mimeGeneric;
  delete mimeGlob;
  delete mimeIcons;
  delete folderIcons;
  delete thumbs;
  delete icons;
  delete rootItem;
  delete iconFactory;
}
//---------------------------------------------------------------------------

/**
 * @brief Deletes icon cache
 */
void myModel::clearIconCache() {
  folderIcons->clear();
  mimeIcons->clear();
  QFile(QString("%1/folder.cache").arg(Common::configDir())).remove();
  QFile(QString("%1/file.cache").arg(Common::configDir())).remove();
}

void myModel::forceRefresh()
{
    qDebug() << "force refresh model view";
    beginResetModel();
    endResetModel();
}
//---------------------------------------------------------------------------

/**
 * @brief Sets whether use real mime types or not
 * @param realMimeTypes
 */
void myModel::setRealMimeTypes(bool realMimeTypes) {
  this->realMimeTypes = realMimeTypes;
}
//---------------------------------------------------------------------------

/**
 * @brief Returns true if real mime types are used
 * @return true if real mime types are used
 */
void myModel::setFileColors(bool enabled) {
  fileColors = enabled;
}
//---------------------------------------------------------------------------

bool myModel::isRealMimeTypes() const {
  return realMimeTypes;
}
//---------------------------------------------------------------------------

/**
 * @brief Returns mime utils
 * @return mime utils
 */
MimeUtils* myModel::getMimeUtils() const {
  return mimeUtilsPtr;
}
//---------------------------------------------------------------------------

QModelIndex myModel::index(int row, int column, const QModelIndex &parent) const
{
    if(parent.isValid() && parent.column() != 0) { return QModelIndex(); }

    myModelItem *parentItem = static_cast<myModelItem*>(parent.internalPointer());
    if(!parentItem) { parentItem = rootItem; }

    myModelItem *childItem = parentItem->childAt(row);
    if(childItem) { return createIndex(row, column, childItem); }

    return QModelIndex();
}

//---------------------------------------------------------------------------------------
QModelIndex myModel::index(const QString& path) const
{
    myModelItem *item = rootItem->matchPath(path.split(SEPARATOR),0);
    if(item) { return createIndex(item->childNumber(),0,item); }
    return QModelIndex();
}

//---------------------------------------------------------------------------------------
QModelIndex myModel::parent(const QModelIndex &index) const
{
    if(!index.isValid()) { return QModelIndex(); }

    myModelItem *childItem = static_cast<myModelItem*>(index.internalPointer());

    if(!childItem) { return QModelIndex(); }

    myModelItem *parentItem = childItem->parent();

    if (!parentItem || parentItem == rootItem) { return QModelIndex(); }

    return createIndex(parentItem->childNumber(), 0, parentItem);
}

//---------------------------------------------------------------------------------------
bool myModel::isDir(const QModelIndex &index)
{
    if (!index.isValid()) { return false; }
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if(item && item != rootItem) { return item->fileInfo().isDir(); }
    return false;
}

//---------------------------------------------------------------------------------------
QFileInfo myModel::fileInfo(const QModelIndex &index)
{
    if (!index.isValid()) { return QFileInfo(); }
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if(item) { return item->fileInfo(); }
    return QFileInfo();
}

//---------------------------------------------------------------------------------------
qint64 myModel::size(const QModelIndex &index)
{
    if (!index.isValid()) { return 0; }
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if(item) { return Common::fileSize(item->fileInfo()); }
    return 0;
}

//---------------------------------------------------------------------------------------
QString myModel::fileName(const QModelIndex &index)
{
    if (!index.isValid()) { return QString(); }
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if(item) { return item->fileName(); }
    return QString();
}

//---------------------------------------------------------------------------------------
QString myModel::filePath(const QModelIndex &index)
{
    if (!index.isValid()) { return QString(); }
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if(item) { return item->absoluteFilePath(); }
    return QString();
}

//---------------------------------------------------------------------------------------
QString myModel::getMimeType(const QModelIndex &index)
{
    if (!index.isValid()) { return QString(); }
    qDebug() << "myModel getMimeType";
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if(item->mMimeType.isNull()) {
        if(realMimeTypes) { item->mMimeType = mimeUtilsPtr->getMimeType(item->absoluteFilePath()); }
        else {
            if(item->fileInfo().isDir()) item->mMimeType = "folder";
            else item->mMimeType = item->fileInfo().suffix();
            if(item->mMimeType.isNull()) item->mMimeType = "file";
        }
    }
    qDebug() << "item mime" << item->absoluteFilePath() << item->mMimeType;
    return item->mMimeType;
}

//---------------------------------------------------------------------------------------
void myModel::notifyChange()
{
    notifier->setEnabled(0);

    int buffSize = 0;
    ioctl(inotifyFD, FIONREAD, (char *) &buffSize);

    QByteArray buffer;
    buffer.resize(buffSize);
    read(inotifyFD,buffer.data(),buffSize);
    const char *at = buffer.data();
    const char * const end = at + buffSize;

    while (at < end) {
        const inotify_event *event = reinterpret_cast<const inotify_event *>(at);
        int w = event->wd;
        // events about the watched folder itself (e.g. IN_IGNORED) have no name
        const QString fileName = event->len > 0 ? QString::fromLocal8Bit(event->name) : QString();
        if (!fileName.isEmpty() && watchers.contains(w)) {
            changedNames[w].insert(fileName);
            QString path = watchers.value(w);
            if (!path.endsWith("/")) { path.append("/"); }
            path.append(fileName);
            if (!thumbsLoaded || thumbs->contains(path) || thumbsPending.contains(path)) {
                thumbsStale.insert(path);
            }
        }
        if (eventTimer.isActive()) {
            if (w == lastEventID) {
                eventTimer.start(40);
            } else {
                eventTimer.stop();
                notifyProcess(lastEventID);
                lastEventID = w;
                eventTimer.start(40);
            }
        } else {
            lastEventID = w;
            eventTimer.start(40);
        }
        at += sizeof(inotify_event) + event->len;
    }

    notifier->setEnabled(1);
}

//---------------------------------------------------------------------------------------
void myModel::eventTimeout()
{
    notifyProcess(lastEventID);
    eventTimer.stop();
}

//---------------------------------------------------------------------------------------
void myModel::notifyProcess(int eventID)
{
    qDebug() << "notifyProcess" << eventID;
    QString folderChanged;
    const QSet<QString> changed = changedNames.take(eventID);
    if (watchers.contains(eventID)) {
        myModelItem *parent = rootItem->matchPath(watchers.value(eventID).split(SEPARATOR));
        if (parent) {
            parent->dirty = 1;
            QDir dir(parent->absoluteFilePath());
            folderChanged = dir.absolutePath();
            QFileInfoList all = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            QHash<QString, QFileInfo> unknown; // on disk, not in the model
            foreach (const QFileInfo &one, all) { unknown.insert(one.fileName(), one); }
            foreach(myModelItem * child, parent->children()) {
                if (child->dotDot) { continue; } // not a file of this folder
                const QString name = child->fileName();
                bool known = unknown.contains(name);
                if (known && changed.contains(name)
                    && unknown.value(name).isDir() != child->fileInfo().isDir()) {
                    known = false; // a file replaced by a folder, or the reverse
                }
                if (known) {
                    unknown.remove(name);
                    // the size, date... can be different now
                    if (changed.contains(name)) { refreshItem(child->absoluteFilePath()); }
                } else {
                    //must have been deleted, remove from model
                    emit aboutToRemoveItem(child->absoluteFilePath());
                    removeWatchers(child->absoluteFilePath());
                    beginRemoveRows(index(parent->absoluteFilePath()),child->childNumber(),child->childNumber());
                    parent->removeChild(child);
                    endRemoveRows();
                }
            }
            foreach(QFileInfo one, all) {
                if (!unknown.contains(one.fileName())) { continue; } // only new items
                beginInsertRows(index(parent->absoluteFilePath()),parent->childCount(),parent->childCount());
                new myModelItem(one,parent);
                endInsertRows();
            }
        }
    } else {
        inotify_rm_watch(inotifyFD,eventID);
        watchers.remove(eventID);
    }
    if (!folderChanged.isEmpty()) {
        qDebug() << "folder modified" << folderChanged;
        emit reloadDir(folderChanged);
    }
}

//---------------------------------------------------------------------------------
/**
 * @brief Stops watching a folder that was removed or renamed, and the folders
 * inside it
 */
void myModel::removeWatchers(const QString &path)
{
    foreach (int wd, watchers.keys()) {
        const QString watched = watchers.value(wd);
        if (watched != path && !watched.startsWith(path + SEPARATOR)) { continue; }
        inotify_rm_watch(inotifyFD, wd);
        watchers.remove(wd);
        changedNames.remove(wd);
    }
}

//---------------------------------------------------------------------------------
void myModel::addWatcher(myModelItem *item)
{
    qDebug() << "addWatcher" << item->absoluteFilePath();
    while(item != rootItem) {
        watchers.insert(inotify_add_watch(inotifyFD, item->absoluteFilePath().toLocal8Bit(), IN_CREATE | IN_MODIFY | IN_MOVE | IN_DELETE),item->absoluteFilePath()); //IN_ONESHOT | IN_ALL_EVENTS)
        item->watched = 1;
        item = item->parent();
    }
}

//---------------------------------------------------------------------------------
bool myModel::setRootPath(const QString& path)
{
    currentRootPath = path;

    myModelItem *item = rootItem->matchPath(path.split(SEPARATOR));

    if (item == nullptr) {
        QMessageBox::warning(nullptr, tr("No such directory"), tr("Directory requested does not exists."));
        return false;
    }

    if (!item->watched) { addWatcher(item); }
    if (!item->walked || !item->watched) {
        populateItem(item);
        setDotDot(item);
        return false;
    } else {
        setDotDot(item);
        if(item->dirty) { //model is up to date, but view needs to be invalidated
            item->dirty = false;
            return true;
        }
    }
    return false;
}

//---------------------------------------------------------------------------------
/**
 * @brief Moves the ".." entry (go to the parent folder) to the given folder:
 * only the current folder has one. The file views (detail, list and icons)
 * show it, see viewsSortProxyModel::setShowDotDot(); the folder tree does
 * not.

 * @param folder the current folder
 */
void myModel::setDotDot(myModelItem *folder)
{
    const QString path = folder ? folder->absoluteFilePath() : QString();

    // remove it from the previous folder, unless another view shows it
    if (!dotDotFolder.isEmpty() && dotDotFolder != path) {
        if (!shownFolders.contains(dotDotFolder)) {
            myModelItem *old = rootItem->matchPath(dotDotFolder.split(SEPARATOR));
            if (old) { removeDotDot(old); }
        }
        dotDotFolder.clear();
    }

    // "/" has no parent folder
    if (!folder || folder == rootItem || path.isEmpty() || path == "/") { return; }
    dotDotFolder = path;
    addDotDot(folder);
}

//---------------------------------------------------------------------------------
/**
 * @brief Adds the ".." entry to a folder that does not have it yet
 */
void myModel::addDotDot(myModelItem *folder)
{
    if (!folder || folder == rootItem) { return; }
    const QString path = folder->absoluteFilePath();
    if (path.isEmpty() || path == "/") { return; }

    foreach (myModelItem *child, folder->children()) {
        if (child->dotDot) { return; } // already there
    }

    const int row = folder->children().count();
    beginInsertRows(index(path), row, row);
    myModelItem *dotDot = new myModelItem(QFileInfo(QFileInfo(path).absolutePath()), folder);
    dotDot->dotDot = true;
    dotDot->walked = true; // no children: it cannot be expanded
    endInsertRows();
}

//---------------------------------------------------------------------------------
/**
 * @brief Sets the folders shown by the file views besides the current one
 * (see setRootPath()). With a split view each view shows a folder: all of
 * them have a ".." entry, not only the current folder.
 */
void myModel::setShownFolders(const QStringList &folders)
{
    QStringList cleaned;
    foreach (QString folder, folders) {
        folder = QDir::cleanPath(folder);
        if (!folder.isEmpty() && !cleaned.contains(folder)) { cleaned.append(folder); }
    }

    // folders that are no longer shown lose their ".."
    foreach (QString old, shownFolders) {
        if (cleaned.contains(old) || old == dotDotFolder) { continue; }
        myModelItem *item = rootItem->matchPath(old.split(SEPARATOR));
        if (item) { removeDotDot(item); }
    }
    shownFolders = cleaned;

    foreach (QString folder, shownFolders) {
        if (folder == "/") { continue; }
        myModelItem *item = rootItem->matchPath(folder.split(SEPARATOR));
        if (item && item->walked) { addDotDot(item); }
    }
}

//---------------------------------------------------------------------------------
/**
 * @brief Loads and watches a folder that is shown without being the current
 * one (a view of a split view, after the model was reset). No rows are
 * announced: to be called before a view shows the folder, like setRootPath().
 */
void myModel::loadFolder(const QString &path)
{
    myModelItem *item = rootItem->matchPath(path.split(SEPARATOR));
    if (item == nullptr) { return; }
    if (!item->watched) { addWatcher(item); }
    if (!item->walked) { populateItem(item); }
}

//---------------------------------------------------------------------------------
void myModel::removeDotDot(myModelItem *folder)

{
    foreach (myModelItem *child, folder->children()) {
        if (!child->dotDot) { continue; }
        const int row = child->childNumber();
        beginRemoveRows(index(folder->absoluteFilePath()), row, row);
        folder->removeChild(child);
        endRemoveRows();
    }
}

//---------------------------------------------------------------------------------
bool myModel::isDotDot(const QModelIndex &index) const
{
    if (!index.isValid()) { return false; }
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    return item && item->dotDot;
}

QString myModel::getRootPath()
{
    return currentRootPath;
}

//---------------------------------------------------------------------------------------
bool myModel::canFetchMore (const QModelIndex & parent) const
{
    myModelItem *item = static_cast<myModelItem*>(parent.internalPointer());

    if(item) {
        if(item->walked) { return false; }
    }

    return true;

}

bool myModel::hasChildren(const QModelIndex &parent) const
{
    if (!parent.isValid()) { return true; }
    myModelItem *item = static_cast<myModelItem*>(parent.internalPointer());
    if (item && item->dotDot) { return false; }
    if (item && item->fileInfo().isDir()) {
        // only needs to know if there is at least one entry
        QDirIterator it(item->fileInfo().absoluteFilePath(),
                        QDir::NoDotAndDotDot|QDir::AllEntries|QDir::System);
        return it.hasNext();
    }
    return false;
}

//---------------------------------------------------------------------------------------
void myModel::fetchMore (const QModelIndex & parent)
{
    myModelItem *item = static_cast<myModelItem*>(parent.internalPointer());

    if (item) {
        populateItem(item);
        emit dataChanged(parent,parent);
    }
}

//---------------------------------------------------------------------------------------
void myModel::populateItem(myModelItem *item)
{
    if (item == nullptr) { return; }
    item->walked = 1;

    QDir dir(item->absoluteFilePath());
    QFileInfoList all = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);

    foreach(QFileInfo one, all) { new myModelItem(one,item); }
}

//---------------------------------------------------------------------------------
int myModel::columnCount(const QModelIndex &parent) const
{
    return (parent.column() > 0) ? 0 : 5;
}

//---------------------------------------------------------------------------------------
int myModel::rowCount(const QModelIndex &parent) const
{
    myModelItem *item = static_cast<myModelItem*>(parent.internalPointer());
    if(item) { return item->childCount(); }
    return rootItem->childCount();
}

//---------------------------------------------------------------------------------
void myModel::refresh()
{
    myModelItem *item = rootItem->matchPath(QStringList("/"));

    //free all inotify watches
    foreach(int w, watchers.keys()) { inotify_rm_watch(inotifyFD,w); }
    watchers.clear();

    beginResetModel();
    if (item) { item->clearAll(); }
    endResetModel();
}

//---------------------------------------------------------------------------------
void myModel::update()
{
    myModelItem *item = rootItem->matchPath(currentRootPath.split(SEPARATOR));
    if (item == nullptr) { return; }
    foreach(myModelItem *child, item->children()) { child->refreshFileInfo(); }
}

//---------------------------------------------------------------------------------
void myModel::refreshItem(const QString &path)
{
    myModelItem *item = rootItem->matchPath(path.split(SEPARATOR));
    if (item == nullptr || item->parent() == nullptr) { return; }
    item->refreshFileInfo(); // also forgets its type and permissions
    icons->remove(item->absoluteFilePath());
    const QModelIndex first = index(path);
    if (!first.isValid()) { return; }
    emit dataChanged(first, first.sibling(first.row(), columnCount(first.parent()) - 1));
}

//---------------------------------------------------------------------------------
void myModel::refreshItems()

{
    myModelItem *item = rootItem->matchPath(currentRootPath.split(SEPARATOR));
    if (item == nullptr) { return; }
    qDebug() << "refresh items";
    // The items are destroyed and recreated: views and proxies must be told
    // before, otherwise they keep indexes pointing to deleted items.
    beginResetModel();
    item->clearAll();
    populateItem(item);
    endResetModel();
    // clearAll() removed the ".." entry as well
    setDotDot(item);
}

//---------------------------------------------------------------------------------
// The model can still not know an item created by another program
static bool existsOnDisk(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

//---------------------------------------------------------------------------------
QModelIndex myModel::insertFolder(QModelIndex parent)
{
    myModelItem *item = static_cast<myModelItem*>(parent.internalPointer());

    int num = 0;
    QString name;

    do {
        num++;
        name = QString("new_folder%1").arg(num);
    }
    while(item->hasChild(name) || existsOnDisk(currentRootPath + "/" + name));


    QDir temp(currentRootPath);
    if(!temp.mkdir(name)) { return QModelIndex(); }

    beginInsertRows(parent,item->childCount(),item->childCount());
    new myModelItem(QFileInfo(currentRootPath + "/" + name),item);
    endInsertRows();

    return index(item->childCount() - 1,0,parent);
}

//---------------------------------------------------------------------------------
QModelIndex myModel::insertFile(QModelIndex parent)
{
    myModelItem *item = static_cast<myModelItem*>(parent.internalPointer());

    int num = 0;
    QString name;

    do {
        num++;
        name = QString("new_file%1").arg(num);
    }
    while (item->hasChild(name) || existsOnDisk(currentRootPath + "/" + name));


    QFile temp(currentRootPath + "/" + name);
    // never open (and empty) a file that already exists
    if(!temp.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { return QModelIndex(); }
    temp.close();

    beginInsertRows(parent,item->childCount(),item->childCount());
    new myModelItem(QFileInfo(temp),item);
    endInsertRows();

    return index(item->childCount()-1,0,parent);
}

//---------------------------------------------------------------------------------
Qt::DropActions myModel::supportedDropActions() const
{
    return Qt::CopyAction | Qt::MoveAction;
}

//---------------------------------------------------------------------------------
QStringList myModel::mimeTypes() const
{
    return QStringList("text/uri-list");
}

//---------------------------------------------------------------------------------
QMimeData * myModel::mimeData(const QModelIndexList & indexes) const
{
    QMimeData *data = new QMimeData();

    QList<QUrl> files;

    foreach(QModelIndex index, indexes) {
        myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
        QUrl url = QUrl::fromLocalFile(item->absoluteFilePath());
        if (!files.contains(url)) { files.append(url); }
    }

    data->setUrls(files);
    return data;
}


//---------------------------------------------------------------------------------
void myModel::cacheInfo()
{
    QFile fileIcons(QString("%1/file.cache").arg(Common::configDir()));
    if (fileIcons.open(QIODevice::WriteOnly)) {
        QDataStream out(&fileIcons);
        out << *mimeIcons;
        fileIcons.close();
    }

    fileIcons.setFileName(QString("%1/folder.cache").arg(Common::configDir()));
    if (fileIcons.open(QIODevice::WriteOnly)) {
        QDataStream out(&fileIcons);
        out.setDevice(&fileIcons);
        out << *folderIcons;
        fileIcons.close();
    }

    if (thumbsChanged) {
        thumbsChanged = false;
        fileIcons.setFileName(QString("%1/thumbs.cache").arg(Common::configDir()));
        if(fileIcons.size() > 10000000) { fileIcons.remove(); }
        else {
            if (fileIcons.open(QIODevice::WriteOnly)) {
                QDataStream out(&fileIcons);
                out.setDevice(&fileIcons);
                out << *thumbs;
                fileIcons.close();
            }
        }
    }
}

//---------------------------------------------------------------------------

/**
 * @brief Sets indicator whether show thumbnails of pictures
 * @param icons
 */
void myModel::setMode(bool icons) {
  showThumbs = icons;
}
//---------------------------------------------------------------------------

/**
 * @brief Loads mime types
 */
void myModel::loadMimeTypes() const {
    QMapIterator<QString, QString> globs(Common::getMimesGlobs(qApp->applicationFilePath()));
    while(globs.hasNext()) {
        globs.next();
        mimeGlob->insert(globs.value(), globs.key());
    }
    QMapIterator<QString, QString> generic(Common::getMimesGeneric(qApp->applicationFilePath()));
    while(generic.hasNext()) {
        generic.next();
        mimeGeneric->insert(generic.key(), generic.value());
    }
}
//---------------------------------------------------------------------------

/**
 * @brief Loads thumbnails: finds out which ones are missing and has them made
 * by a worker thread. The model and its hashes are only used here, in the GUI
 * thread; the worker gets a list of paths.
 * @param indexes
 */
void myModel::loadThumbs(const QModelIndexList &indexes) {

  if (indexes.isEmpty()) { return; }

  // Loads thumbnails from cache
  if (!thumbsLoaded) {
    thumbsLoaded = true;
    QFile fileIcons(QString("%1/thumbs.cache").arg(Common::configDir()));
    if (fileIcons.open(QIODevice::ReadOnly)) {
      QDataStream out(&fileIcons);
      out >> *thumbs;
      fileIcons.close();
    }
  }

  QStringList files;
  QString folder;
  bool update = false; // is there already a thumbnail to show?
  foreach (const QModelIndex &item, indexes) {
    const QString path = filePath(item);
    if (path.isEmpty()) { continue; }
    if (folder.isEmpty()) { folder = QFileInfo(path).absolutePath(); }

    // files that were changed get a new thumbnail
    if (!thumbsStale.remove(path)) {
      if (thumbs->contains(path)) { update = true; continue; }
      if (thumbsPending.contains(path)) { continue; }
    }
    thumbsPending.insert(path);
    files.append(path);
  }

  for (int i = thumbsWorkers.size() - 1; i >= 0; --i) {
    if (thumbsWorkers.at(i).isFinished()) { thumbsWorkers.removeAt(i); }
  }
  if (!files.isEmpty() || update) {
    thumbsWorkers.append(QtConcurrent::run([this, files, folder, update]() {
      makeThumbs(files, folder, update);
    }));
  }
}

/**
 * @brief Makes thumbnails (worker thread). The results are handed over to the
 * GUI thread. ~myModel() waits for this function.
 * @param files
 * @param folder that holds the files
 * @param update emit thumbUpdate() even without new thumbnails
 */
void myModel::makeThumbs(const QStringList &files, const QString &folder, bool update) {

  foreach (const QString &path, files) {
    if (thumbsStop) { return; }

    // Types that should be thumbnailed
    const QString mimetype = MimeUtils::getMimeType(path);
    QByteArray thumb;
    if (mimetype.startsWith(QString("image"))
#ifdef WITH_MAGICK
        || mimetype == QString("application/pdf")
#ifdef WITH_FFMPEG
        || mimetype.startsWith(QString("video"))
        || mimetype == QString("audio/mpeg")
#endif
#endif
        || path.endsWith(".desktop")
        )
    { thumb = getThumb(path); }

    if (!thumb.isEmpty()) { update = true; }
    QMetaObject::invokeMethod(this, [this, path, thumb]() {
      thumbsPending.remove(path);
      if (thumb.isEmpty()) { return; }
      thumbs->insert(path, thumb);
      icons->remove(path); // made from the previous thumbnail
      thumbsChanged = true;
    }, Qt::QueuedConnection);
  }

  if (update) {
    QMetaObject::invokeMethod(this, [this, folder]() {
      emit thumbUpdate(folder);
    }, Qt::QueuedConnection);
  }
}

//---------------------------------------------------------------------------

/**
 * @brief Creates thumbnail for given item
 * @param item
 * @return thumbnail
 */
QByteArray myModel::getThumb(QString item) {

  if (item.isEmpty()) { return QByteArray(); }
  if (item.endsWith(".desktop")) {
      QString iconFile = Common::findIcon("", QIcon::themeName(), Common::getDesktopIcon(item));
      if (!iconFile.isEmpty()) {
          QImage pix(iconFile); // no QPixmap outside the GUI thread
          if (!pix.isNull()) {
              QByteArray raw;
              QBuffer buffer(&raw);
              buffer.open(QIODevice::WriteOnly);
              pix.save(&buffer, "PNG");
              return raw;
          }
      }
      return QByteArray();
  }
#ifdef WITH_MAGICK
#ifdef WITH_FFMPEG
  QString itemMime = MimeUtils::getMimeType(item);
  if (itemMime.startsWith(QString("video"))) {
      QByteArray coverart =  getVideoFrame(item, true);
      if (coverart.size()>0) { return coverart; }
      return getVideoFrame(item, false);
  } else if (itemMime == QString("audio/mpeg")) {
      return getVideoFrame(item, true);
  }
#endif
  QByteArray result;
  qDebug() << "generate thumbnail for" << item;
  try {
      Magick::Image background(Magick::Geometry(128, 128), Magick::ColorRGB(0, 0, 0));
#ifndef OLDMAGICK
      background.quiet(true);
#endif
#if MagickLibVersion >= 0x700
      background.alpha(true);
#else
      background.matte(true);
#endif
      background.backgroundColor(background.pixelColor(0,0));
      background.transparent(background.pixelColor(0,0));

      Magick::Image thumb;
#ifndef OLDMAGICK
      thumb.quiet(true);
#endif
      QString filename = item;
      thumb.read(filename.toUtf8().data());
      thumb.scale(Magick::Geometry(128, 128));
      if (thumb.depth()>8) { thumb.depth(8); }
      int offsetX = 0;
      int offsetY = 0;
      if (thumb.columns()<background.columns()) {
          offsetX = (background.columns()-thumb.columns())/2;
      }
      if (thumb.rows()<background.rows()) {
          offsetY = (background.rows()-thumb.rows())/2;
      }
      background.composite(thumb, offsetX, offsetY, Magick::OverCompositeOp);
      background.magick("BMP");
      Magick::Blob buffer;
      background.write(&buffer);
      result = QByteArray((char*)buffer.data(), buffer.length());
  }
  catch(Magick::Error &error_ ) {
      qWarning() << error_.what();
  }
  catch(Magick::Warning &warn_ ) {
      qWarning() << warn_.what();
  }
  return result;
#else
  // Thumbnail image
  QImage theThumb, background;
  QImageReader pic(item);
  int w = pic.size().width();
  int h = pic.size().height();

  // Background
  background = QImage(128, 128, QImage::Format_RGB32);
  background.fill(QApplication::palette().color(QPalette::Base).rgb());

  // Scale image and create its shadow template (background.png)
  if (w > 128 || h > 128) {
    pic.setScaledSize(QSize(123, 93));
    QImage temp = pic.read();
    theThumb.load(":/images/background.png");
    QPainter painter(&theThumb);
    painter.drawImage(QPoint(0, 0), temp);
  } else {
    pic.setScaledSize(QSize(64, 64));
    theThumb = pic.read();
  }

  // Draw thumbnail picture
  QPainter painter(&background);
  painter.drawImage(QPoint((123 - theThumb.width()) / 2,
                           (115 - theThumb.height()) / 2), theThumb);

  // Write it to buffer
  QBuffer buffer;
  QImageWriter writer(&buffer, "jpg");
  writer.setQuality(50);
  writer.write(background);
  return buffer.buffer();
#endif
}

#ifdef WITH_FFMPEG
QByteArray myModel::getVideoFrame(QString file, bool getEmbedded, int videoFrame, int pixSize)
{
    qDebug() << "getVideoFrame" << file << getEmbedded << videoFrame << pixSize;
    QByteArray result;
    if (file.isEmpty()) { return result; }

    AVCodecContext  *pCodecCtx;
    AVFormatContext *pFormatCtx = avformat_alloc_context();
    AVFrame *pFrame, *pFrameRGB;

    qDebug() << "open media file";
    if (avformat_open_input(&pFormatCtx,file.toUtf8().data(),
                            nullptr,
                            nullptr) != 0) { return result; }
    if (avformat_find_stream_info(pFormatCtx,
                                  nullptr) < 0) { return result; }

    av_dump_format(pFormatCtx, 0, file.toUtf8().data(), 0);
    int videoStream = -1;
    int possibleVideoCover = -1;

    qDebug() << "get video stream";
    for (int i=0; i < (int)pFormatCtx->nb_streams; i++) {
        if(pFormatCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (pFormatCtx->streams[i]->codecpar->codec_id == AV_CODEC_ID_MJPEG ||
                pFormatCtx->streams[i]->codecpar->codec_id == AV_CODEC_ID_PNG ||
                pFormatCtx->streams[i]->codecpar->codec_id == AV_CODEC_ID_GIF ||
                pFormatCtx->streams[i]->codecpar->codec_id == AV_CODEC_ID_TIFF ||
                pFormatCtx->streams[i]->codecpar->codec_id == AV_CODEC_ID_BMP) {
                possibleVideoCover = i;
            }
            if (videoStream<0) { videoStream = i; }
            //break;
        }
    }
    if (possibleVideoCover>-1 && getEmbedded) {
        qDebug() << "FOUND COVER?";
        videoStream = possibleVideoCover;
    }
    if (videoStream == -1) { return result; }

    qDebug() << "find decoder";
    const auto pCodec = avcodec_find_decoder(pFormatCtx->streams[videoStream]->codecpar->codec_id);
    pCodecCtx = avcodec_alloc_context3(nullptr);
    if (pCodec == nullptr || pCodecCtx == nullptr) { return result; }
    if (avcodec_parameters_to_context(pCodecCtx,
                                      pFormatCtx->streams[videoStream]->codecpar)<0)
    { return result; }
    if (avcodec_open2(pCodecCtx,
                     pCodec,
                     nullptr) < 0) { return result; }

    qDebug() << "check for embedded?" << getEmbedded;
    if (getEmbedded) {
        if (pFormatCtx->streams[videoStream]->disposition == AV_DISPOSITION_ATTACHED_PIC) {
            AVPacket pkt = pFormatCtx->streams[videoStream]->attached_pic;
            if (pkt.size>0) {
                QByteArray attachedPix = QByteArray(reinterpret_cast<const char*>(pkt.data),
                                                    pkt.size);
                if (attachedPix.length()>0) {
                    qDebug() << "got embedded picture";
                    avcodec_free_context(&pCodecCtx);
                    avformat_close_input(&pFormatCtx);
                    //return attachedPix;


                    qDebug() << "prepare thumbnail for" << file;
                    try {
                        Magick::Image thumb(Magick::Blob(attachedPix, attachedPix.length()));

                        Magick::Image background(Magick::Geometry((size_t)pixSize,
                                                                  (size_t)pixSize),
                                                 Magick::Color("black"));
#if MagickLibVersion >= 0x700
                        background.alpha(true);
#else
                        background.matte(true);
#endif
                        background.backgroundColor(background.pixelColor(0,0));
                        background.transparent(background.pixelColor(0,0));

                        thumb.scale(Magick::Geometry((size_t)pixSize,
                                                     (size_t)pixSize));
                        int offsetX = 0;
                        int offsetY = 0;
                        if (thumb.columns()<background.columns()) {
                            offsetX = (int)(background.columns()-thumb.columns())/2;
                        }
                        if (thumb.rows()<background.rows()) {
                            offsetY = (int)(background.rows()-thumb.rows())/2;
                        }
                        background.composite(thumb,
                                             offsetX,
                                             offsetY,
                                             MagickCore::OverCompositeOp);
                        background.magick("BMP");
                        Magick::Blob buffer;
                        background.write(&buffer);
                        result = QByteArray((char*)buffer.data(),
                                            (int)buffer.length());
                        qDebug() << "thumbnail is done" << file;
                    }
                    catch(Magick::Error &error_ ) {
                        qWarning() << error_.what();
                    }
                    catch(Magick::Warning &warn_ ) {
                        qWarning() << warn_.what();
                    }

                }
            }
        }
        avcodec_free_context(&pCodecCtx);
        avformat_close_input(&pFormatCtx);
        return  result;
    }

    qDebug() << "setup frame";
    pFrame    = av_frame_alloc();
    pFrameRGB = av_frame_alloc();

    uint8_t *buffer;
    int numBytes;

    AVPixelFormat  pFormat = AV_PIX_FMT_BGR24;
    numBytes = av_image_get_buffer_size(pFormat,
                                        pCodecCtx->width,
                                        pCodecCtx->height,
                                        16);
    buffer = (uint8_t *) av_malloc(numBytes*sizeof(uint8_t));
    av_image_fill_arrays(pFrameRGB->data,
                         pFrameRGB->linesize,
                         buffer,
                         pFormat,
                         pCodecCtx->width,
                         pCodecCtx->height,
                         1);

    qDebug() << "calculate frame to get";
    int res;
    int frameFinished;
    AVPacket packet;
    int currentFrame = 0;
    bool fetchFrame = false;
    double fps = av_q2d(pFormatCtx->streams[videoStream]->r_frame_rate);
    double dur = static_cast<double>(pFormatCtx->duration)/AV_TIME_BASE;
    int maxFrame = qRound((dur*fps)/2);
    if (videoFrame>=0) { maxFrame = videoFrame; }

    qDebug() << "we need to get frame" << maxFrame;
    int64_t seekT = (int64_t(maxFrame) *
                     pFormatCtx->streams[videoStream]->r_frame_rate.den *
                     pFormatCtx->streams[videoStream]->time_base.den) /
                     (int64_t(pFormatCtx->streams[videoStream]->r_frame_rate.num) *
                     pFormatCtx->streams[videoStream]->time_base.num);
    if (av_seek_frame(pFormatCtx, videoStream, seekT, AVSEEK_FLAG_BACKWARD) >= 0) {
              av_init_packet(&packet);
              currentFrame = maxFrame;
    }
    while((res = av_read_frame(pFormatCtx,&packet)>=0)) {
        qDebug() << "at current frame" << currentFrame;
        if (currentFrame>=maxFrame) { fetchFrame = true; }
        if (packet.stream_index == videoStream){
            if (!fetchFrame) {
                currentFrame++;
                continue;
            }

            qDebug() << "get frame" << currentFrame;
            int ret = avcodec_send_packet(pCodecCtx, &packet);
            if (ret<0) { continue; }
            ret = avcodec_receive_frame(pCodecCtx, pFrame);
            if (ret>=0) { frameFinished = true; }
            else { continue; }

            if (frameFinished) {
                qDebug() << "extract image from frame" << currentFrame;
                struct SwsContext * img_convert_ctx;
                img_convert_ctx = sws_getCachedContext(nullptr,
                                                       pCodecCtx->width,
                                                       pCodecCtx->height,
                                                       pCodecCtx->pix_fmt,
                                                       pCodecCtx->width,
                                                       pCodecCtx->height,
                                                       AV_PIX_FMT_BGR24,
                                                       SWS_BICUBIC,
                                                       nullptr,
                                                       nullptr,
                                                       nullptr);
                sws_scale(img_convert_ctx,
                          ((AVFrame*)pFrame)->data,
                          ((AVFrame*)pFrame)->linesize,
                          0,
                          pCodecCtx->height,
                          ((AVFrame*)pFrameRGB)->data,
                          ((AVFrame*)pFrameRGB)->linesize);

                qDebug() << "prepare thumbnail for" << file;
                try {
                    Magick::Image background(Magick::Geometry((size_t)pixSize,
                                                              (size_t)pixSize),
                                             Magick::Color("black"));
#if MagickLibVersion >= 0x700
                    background.alpha(true);
#else
                    background.matte(true);
#endif
                    background.backgroundColor(background.pixelColor(0,0));
                    background.transparent(background.pixelColor(0,0));

                    Magick::Image thumb((size_t)pFrame->width,
                                        (size_t)pFrame->height,
                                        "BGR",
                                        Magick::CharPixel,
                                        pFrameRGB->data[0]);
                    thumb.scale(Magick::Geometry((size_t)pixSize,
                                                 (size_t)pixSize));
                    int offsetX = 0;
                    int offsetY = 0;
                    if (thumb.columns()<background.columns()) {
                        offsetX = (int)(background.columns()-thumb.columns())/2;
                    }
                    if (thumb.rows()<background.rows()) {
                        offsetY = (int)(background.rows()-thumb.rows())/2;
                    }
                    background.composite(thumb,
                                         offsetX,
                                         offsetY,
                                         MagickCore::OverCompositeOp);
                    background.magick("BMP");
                    Magick::Blob buffer;
                    background.write(&buffer);
                    result = QByteArray((char*)buffer.data(),
                                        (int)buffer.length());
                    qDebug() << "thumbnail is done" << file;
                }
                catch(Magick::Error &error_ ) {
                    qWarning() << error_.what();
                }
                catch(Magick::Warning &warn_ ) {
                    qWarning() << warn_.what();
                }

                av_packet_unref(&packet);
                sws_freeContext(img_convert_ctx);
                break;
            }
            currentFrame++;
        }
    }

    av_packet_unref(&packet);
    avcodec_free_context(&pCodecCtx);
    av_free(pFrame);
    av_free(pFrameRGB);
    avformat_close_input(&pFormatCtx);

    return result;
}
#endif
//---------------------------------------------------------------------------

/**
 * @brief Returns model data (information about directories and files)
 * @param index
 * @param role
 * @return model data
 */
QVariant myModel::data(const QModelIndex & index, int role) const {
  // Retrieve model item
  myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
  if (!item) { return QVariant(); }

  // ".." entry: only a name and an icon
  if (item->dotDot) {
    switch (role) {
    case Qt::DisplayRole:
    case Qt::EditRole:
      return index.column() == 0 ? QVariant(QString("..")) : QVariant(QString());
    case Qt::DecorationRole:
      if (index.column() != 0) { return QVariant(); }
      return QIcon::fromTheme("go-up", iconFactory->icon(QFileIconProvider::Folder));
    case Qt::ForegroundRole:
      return colors.windowText();
    default:
      return QVariant();
    }
  }

  // Color of filename (depends on file type)
  if (role == Qt::ForegroundRole) {
    if (!fileColors) { return colors.windowText(); }
    // Dark background (e.g. "Dark mode"): use lighter colors with good
    // contrast; light background: keep the original colors.
    const bool darkBackground = colors.color(QPalette::Base).lightness() < 128;
    QFileInfo type(item->fileInfo());
    if (cutItems.contains(type.filePath())) {
      return colors.windowText();
    } else if (type.isSymLink() && !type.exists()) {
      // broken link: the target does not exist (exists() follows the link)
      return QBrush(darkBackground ? QColor(255,110,110) : QColor(200,0,0));
    } else if (type.isHidden()) {
      return darkBackground ? QBrush(QColor(175,175,175)) : colors.dark();
    } else if (type.isSymLink()) {
      return darkBackground ? QBrush(QColor(110,190,255)) : colors.link();
    } else if (type.isDir()) {
      return colors.windowText();
    } else if (type.isExecutable()) {
      return QBrush(darkBackground ? QColor(120,220,120) : QColor(Qt::darkGreen));
    }
    // any other file: the normal text color (without it the list and icon
    // delegates painted these names black, unreadable in Dark mode)
    return colors.windowText();
  }
  // Alignment of filename
  else if (role == Qt::TextAlignmentRole) {
    if (index.column() == 1) {
      return QVariant::fromValue(Qt::AlignRight | Qt::AlignVCenter);
    }
  }
  // Display information about file
  else if (role == Qt::DisplayRole) {
    QVariant data;
    switch (index.column()) {
      case 0 :
        data = item->fileName();
        break;
      case 1 :
        data = item->fileInfo().isDir() ? "" : Common::formatSize(
               Common::fileSize(item->fileInfo()));
        break;
      case 2 :
        if (item->mMimeType.isNull()) {
          if (realMimeTypes) {
            item->mMimeType = mimeUtilsPtr->getMimeType(item->absoluteFilePath());
          } else {
            item->mMimeType = item->fileInfo().isDir() ? "folder" :
                              item->fileInfo().suffix();
            if (item->mMimeType.isNull()) { item->mMimeType = "file"; }
          }
        }
        data = item->mMimeType;
        // the type of a symbolic link is the link (mMimeType stays the type
        // of the target, used for "Open with" and the custom actions)
        if (item->fileInfo().isSymLink()) {
          data = item->fileInfo().exists() ? tr("link to %1").arg(item->mMimeType)
                                           : tr("broken link");
        }
        break;
      case 3 :
        data = QLocale::system().toString(item->fileInfo().lastModified(),
                                          QLocale::FormatType::ShortFormat);
        break;
      case 4 : {
        if (item->mPermissions.isNull()) {
          QString str;
          QFile::Permissions perms = item->fileInfo().permissions();
          str.append(perms.testFlag(QFileDevice::ReadOwner) ? "r" : "-" );
          str.append(perms.testFlag(QFileDevice::WriteOwner) ? "w" : "-" );
          str.append(perms.testFlag(QFileDevice::ExeOwner) ? "x" : "-" );
          str.append(perms.testFlag(QFileDevice::ReadGroup) ? "r" : "-" );
          str.append(perms.testFlag(QFileDevice::WriteGroup) ? "w" : "-" );
          str.append(perms.testFlag(QFileDevice::ExeGroup) ? "x" : "-" );
          str.append(perms.testFlag(QFileDevice::ReadOther) ? "r" : "-" );
          str.append(perms.testFlag(QFileDevice::WriteOther) ? "w" : "-" );
          str.append(perms.testFlag(QFileDevice::ExeOther) ? "x" : "-" );
          str.append(" " + item->fileInfo().owner() + " " +
                     item->fileInfo().group());
          item->mPermissions = str;
        }
        return item->mPermissions;
      }
      default :
        data = "";
        break;
    }
    return data;
  }
  // Display file icon
  else if (role == Qt::DecorationRole) {
    if (index.column() != 0) {
      return QVariant();
    }
    QIcon icon = qvariant_cast<QIcon>(findIcon(item));
    // Symbolic links get an emblem, a different one when the target is
    // missing (exists() follows the link)
    const QFileInfo info = item->fileInfo();
    if (info.isSymLink()) { return EmblemIconEngine::withEmblem(icon, !info.exists()); }
    return icon;
  }
  // Display file name
  else if(role == Qt::EditRole) {
    return item->fileName();
  }

  // Tooltip: name, link target, size, type and date
  if (role == Qt::ToolTipRole) {
    if (index.column() != 0) { return QVariant(); }
    const QFileInfo info = item->fileInfo();
    QStringList tip;
    tip << item->fileName();
    if (info.isSymLink()) {
      QString target = tr("Link to: %1").arg(Common::linkTarget(info));
      if (!info.exists()) { target += " " + tr("(broken link)"); }
      tip << target;
    }

    if (!info.isDir()) { tip << tr("Size: %1").arg(Common::formatSize(Common::fileSize(info))); }

    const QString type = index.sibling(index.row(), 2).data(Qt::DisplayRole).toString();
    if (!type.isEmpty()) { tip << tr("Type: %1").arg(type); }
    tip << tr("Modified: %1").arg(QLocale::system().toString(info.lastModified(),
                                                              QLocale::FormatType::ShortFormat));
    return tip.join("\n");
  }

  if (role == Qt::StatusTipRole) {
    return item->fileName();
  }
  return QVariant();
}
//---------------------------------------------------------------------------

/**
 * @brief Finds icon of a file
 * @param item
 * @return icon
 */
QVariant myModel::findIcon(myModelItem *item) const {

  if (item == nullptr) { return  QIcon(); }

  //qDebug() << "findicon" << item->absoluteFilePath();
  // If type of file is directory, return icon of directory
  QFileInfo type(item->fileInfo());
  if (type.isDir()) {
    if (folderIcons->contains(type.fileName())) {
      return folderIcons->value(type.fileName());
    }
#ifdef Q_OS_MAC
    if (type.fileName().endsWith(".app")) {
        return iconFactory->icon(type);
    }
    return QIcon::fromTheme("folder", iconFactory->icon(type));
#else
    return iconFactory->icon(type);
#endif
  }

    // If thumbnails are allowed and current file has it, show it
    if (showThumbs) {
        if (icons->contains(item->absoluteFilePath())) {
            qDebug() << "USING ICON CACHE FOR" << item->absoluteFilePath();
            return *icons->object(item->absoluteFilePath());
        } else if (thumbs->contains(item->absoluteFilePath())) {
            qDebug() << "USING THUMB CACHE FOR" << item->absoluteFilePath();
            QPixmap pic;
            pic.loadFromData(thumbs->value(item->absoluteFilePath()));
            icons->insert(item->absoluteFilePath(), new QIcon(pic), 1);
            return *icons->object(item->absoluteFilePath());
        } else if (!Common::hasThumbnail(item->absoluteFilePath()).isEmpty()) {
            qDebug() << "USING XDG CACHE FOR" << item->absoluteFilePath();
            QPixmap pic;
            pic.load(Common::hasThumbnail(item->absoluteFilePath()));
            icons->insert(item->absoluteFilePath(), new QIcon(pic), 1);
            return *icons->object(item->absoluteFilePath());
        }
    }

  // NOTE: Suffix is resolved using method getRealSuffix instead of suffix()
  // method. It is because files can contain version suffix e.g. .so.1.0.0

  // If there is icon for current suffix then return it
  QString suffix = FileUtils::getRealSuffix(type.fileName()); /*type.suffix();*/
  if (mimeIcons->contains(suffix)) {
      qDebug() << "USING SUFFIX ICON FOR" << suffix << item->absoluteFilePath();
      return mimeIcons->value(suffix);
  }

  // The icon
  QIcon theIcon;

  // If file has not suffix
  if (suffix.isEmpty()) {

    // If file is not executable, read mime type info from the system and create
    // an icon for it
    // NOTE: the icon cannot be cached because this file has not any suffix,
    // however operation 'getMimeType' could cause slowdown
    if (!type.isExecutable()) {
      QString mime = mimeUtilsPtr->getMimeType(type.absoluteFilePath());
      qDebug() << "USING MIME ICON FOR" << mime << item->absoluteFilePath();
      return FileUtils::searchMimeIcon(mime);
    }

    // If file is executable, set suffix to exec and find/create icon for it
    suffix = "exec";
    if (mimeIcons->contains(suffix)) {
      theIcon = mimeIcons->value(suffix);
    } else {
      theIcon = QIcon::fromTheme("application-x-executable", theIcon);
    }
  }
  // If file has unknown suffix (icon hasn't been assigned)
  else {

    // Load mime/suffix associations if they aren't loaded yet
    if (mimeGlob->count() == 0) loadMimeTypes();

    // Retrieve mime type for current suffix, if suffix is not present in list
    // from '/usr/share/mime/globs', its mime has to be detected manually
    QString mimeType = mimeGlob->value(suffix.toLower(), "");
    if (mimeType.isEmpty()) {
      mimeType = mimeUtilsPtr->getMimeType(type.absoluteFilePath());
      mimeGlob->insert(suffix.toLower(), mimeType);
    }

    // Load the icon
    theIcon = FileUtils::searchMimeIcon(mimeType);
  }

  // Insert icon to the list of icons
  mimeIcons->insert(suffix, theIcon);
  return theIcon;
}
//---------------------------------------------------------------------------

/**
 * @brief Finds icon of a file, based on file mime type
 * @param item
 * @return icon
 */
QVariant myModel::findMimeIcon(myModelItem *item) const {

  if (item == nullptr) { return QIcon(); }

  // Retrieve mime and search cache for it
  QString mime = mimeUtilsPtr->getMimeType(item->absoluteFilePath());
  if (mimeIcons->contains(mime)) {
    return mimeIcons->value(mime);
  }

  // Search file system for icon
  QIcon theIcon = FileUtils::searchMimeIcon(mime);
  mimeIcons->insert(mime, theIcon);
  return theIcon;
}

//---------------------------------------------------------------------------

bool myModel::setData(const QModelIndex & index, const QVariant & value, int role)
{
    Q_UNUSED(role)

    //can only set the filename
    myModelItem *item = static_cast<myModelItem*>(index.internalPointer());
    if (!item || !item->parent()) { return false; }

    const QString name = value.toString();
    if (name.isEmpty() || name.contains(SEPARATOR) || name == "." || name == "..") { return false; }
    if (name == item->fileName()) { return true; }

    //physically change the name on disk. A symbolic link is renamed with
    //rename(2): QFile::rename() refuses a broken link (its target does not
    //exist, so to QFile the file does not exist).
    const QString newPath = item->parent()->absoluteFilePath() + SEPARATOR + name;
    bool ok;
    if (item->fileInfo().isSymLink()) {
        ok = !QFileInfo::exists(newPath) && !QFileInfo(newPath).isSymLink()
                && ::rename(QFile::encodeName(item->absoluteFilePath()).constData(),
                            QFile::encodeName(newPath).constData()) == 0;
    } else {
        ok = QFile::rename(item->absoluteFilePath(), newPath);
    }

    //change the details in the modelItem
    if(ok) {
        item->mMimeType.clear();                //clear the suffix/mimetype in case the user changes type
        // changeName() destroys the children of a folder (they are read
        // again on demand), the views must be told
        const int children = item->children().count();
        if (children > 0) { beginRemoveRows(index.sibling(index.row(), 0), 0, children - 1); }
        // the watches of a folder are known by its old path
        const bool wasWatched = item->watched;
        removeWatchers(item->absoluteFilePath());
        item->changeName(name);
        if (children > 0) { endRemoveRows(); }
        if (wasWatched) { addWatcher(item); }
        emit dataChanged(index,index);
    }

    return ok;
}

//---------------------------------------------------------------------------------
bool myModel::remove(const QModelIndex & theIndex)
{
    myModelItem *item = static_cast<myModelItem*>(theIndex.internalPointer());

    QString path = item->absoluteFilePath();

    // A symbolic link is removed as the link itself: listing it would list
    // the folder it points to, and remove the contents of that folder
    if (QFileInfo(path).isSymLink()) {
        const bool removed = QFile::remove(path);
        if (removed) {
            emit aboutToRemoveItem(path);
            beginRemoveRows(index(item->parent()->absoluteFilePath()),item->childNumber(),item->childNumber());
            item->parent()->removeChild(item);
            endRemoveRows();
        }
        return removed;
    }

    //physically remove files from disk

    QDirIterator it(path,QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    QStringList children;

    while (it.hasNext()) { children.prepend(it.next()); }
    children.append(path);

    children.removeDuplicates();

    bool ok = true;
    for (int i = 0; i < children.count(); i++) {
        QFileInfo info(children.at(i));
        // a symlink to a folder is removed as a file (the link itself)
        if(info.isDir() && !info.isSymLink()) {
            int wd = watchers.key(info.filePath(), -1);
            if (wd != -1) {
                inotify_rm_watch(inotifyFD,wd);
                watchers.remove(wd);
            }
            ok &= QDir().rmdir(info.filePath());
        }
        else { ok &= QFile::remove(info.filePath()); }
    }

    //remove from model only if it is really gone from disk
    QFileInfo top(path);
    if (!top.exists() && !top.isSymLink()) {
        emit aboutToRemoveItem(path);
        beginRemoveRows(index(item->parent()->absoluteFilePath()),item->childNumber(),item->childNumber());
        item->parent()->removeChild(item);
        endRemoveRows();
    }
    return ok;
}

//---------------------------------------------------------------------------------

/**
 * @brief Drag drop to current datamodel
 * @param data
 * @param action
 * @param row
 * @param column
 * @param parent
 * @return true if successful
 */
bool myModel::dropMimeData(const QMimeData *data, Qt::DropAction action,
                           int row, int column, const QModelIndex &parent) {

  // Unused
  Q_UNUSED(action);
  Q_UNUSED(row);
  Q_UNUSED(column);

  // If parent is not a directory, exit
  if (!isDir(parent)) {
    return false;
  }

  // Get urls of files
  QList<QUrl> files = data->urls();
  if (files.isEmpty()) { return false; }
  //QStringList cutList;

  // Don't do anything if drag and drop in same folder. The folders are
  // compared by their real paths (they can be reached through a symbolic
  // link); the folder of a dragged link is where the link is, not where
  // its target is.
  const QString folder = QFileInfo(QFileInfo(files.at(0).toLocalFile()).absolutePath())
          .canonicalFilePath();
  if (!folder.isEmpty() && folder == QFileInfo(filePath(parent)).canonicalFilePath()) {
    return false;
  }


  // Holding ctrl is copy, holding shift is move, holding alt is ask
  Qt::KeyboardModifiers mods = QApplication::keyboardModifiers();
  Common::DragMode mode = Common::getDefaultDragAndDrop();
  if (mods == Qt::ControlModifier) {
    mode = Common::getDADctrlMod();
  } else if (mods == Qt::ShiftModifier) {
    mode = Common::getDADshiftMod();
  } else if (mods == Qt::AltModifier) {
    mode = Common::getDADaltMod();
  }


    /*foreach (QUrl item, files) {
      cutList.append(item.path());
    }*/


  // Emit drag drop paste
  emit dragDropPaste(data, filePath(parent), mode);
  return true;
}
//------------------------------------------------------------------------------

QVariant myModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    Q_UNUSED(orientation)

    if(role == Qt::DisplayRole) {
        switch(section) {
        case 0: return tr("Name");
        case 1: return tr("Size");
        case 2: return tr("Type");
        case 4: return tr("Owner");
        case 3: return tr("Date Modified");
        default: return QVariant();
        }
    }

    return QVariant();
}

//---------------------------------------------------------------------------------------
Qt::ItemFlags myModel::flags(const QModelIndex &index) const
{
    if (!index.isValid()) { return Qt::NoItemFlags; }
    // "..": files can be dropped on it (into the parent folder), but it
    // cannot be selected, dragged or renamed (so it is never deleted, cut...)
    if (isDotDot(index)) { return Qt::ItemIsEnabled | Qt::ItemIsDropEnabled; }
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled;
}

//---------------------------------------------------------------------------------
void myModel::addCutItems(QStringList files)
{
    cutItems = files;
}

//---------------------------------------------------------------------------------
void myModel::clearCutItems()
{
    cutItems.clear();
    QFile temp(Common::getTempClipboardFile());
    if (temp.exists()) { temp.remove(); }
}

