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

#ifndef MYMODEL_H
#define MYMODEL_H

#include <QtGui>
#include <QFuture>
#include <atomic>
#include "mymodelitem.h"
#include "mimeutils.h"

#include "common.h"

/**
 * @class myModel
 * @brief holding information about files in FS
 * @author Wittfella
 */
class myModel : public QAbstractItemModel {
  Q_OBJECT
public:

  myModel(bool realMime, MimeUtils* mimeUtils, QObject* parent = nullptr);
  ~myModel();
  void loadMimeTypes() const;
  void cacheInfo();
  void setMode(bool);
  // makes the missing thumbnails in the background; thumbUpdate() is emitted
  // when they are ready. To be called from the GUI thread.
  void loadThumbs(const QModelIndexList &indexes);
  void addCutItems(QStringList);
  void populateItem(myModelItem *item);
  void fetchMore(const QModelIndex & parent);
  void refresh();
  void refreshItems();
  void update();
  // reads again the information of one entry (e.g. a link whose target
  // was changed) and updates the views
  void refreshItem(const QString &path);

  bool remove(const QModelIndex & index );
  bool dropMimeData(const QMimeData *data, Qt::DropAction action, int row,
                    int column, const QModelIndex &parent);
  bool isDir(const QModelIndex &index);
  bool canFetchMore (const QModelIndex & parent) const;
  bool hasChildren(const QModelIndex &parent = QModelIndex()) const;
  bool setRootPath(const QString& path);
  bool isDotDot(const QModelIndex &index) const;
  // Folders shown by the file views besides the current one (split view):
  // they keep their ".." entry and are loaded and watched when needed.
  void setShownFolders(const QStringList &folders);
  void loadFolder(const QString &path);
  QString getRootPath();
  void setRealMimeTypes(bool realMimeTypes);
  void setFileColors(bool enabled);
  bool isRealMimeTypes() const;
  QModelIndex index(int row, int column, const QModelIndex &parent) const;
  QModelIndex index(const QString& path) const;
  QModelIndex parent(const QModelIndex &index) const;
  QModelIndex insertFolder(QModelIndex parent);
  QModelIndex insertFile(QModelIndex parent);
  int rowCount(const QModelIndex &parent) const;
  qint64 size(const QModelIndex &index);
  QString fileName(const QModelIndex &index);
  QString filePath(const QModelIndex &index);
  QString getMimeType(const QModelIndex &index);
  QStringList mimeTypes() const;
  QByteArray getThumb(QString item);
#ifdef WITH_FFMPEG
  QByteArray getVideoFrame(QString file, bool getEmbedded = false, int videoFrame = -1, int pixSize = 128);
#endif
  QFileInfo fileInfo(const QModelIndex &index);
  Qt::DropActions supportedDropActions () const;
  QMimeData* mimeData(const QModelIndexList & indexes) const;
  MimeUtils* getMimeUtils() const;
  QHash<QString,QIcon> *mimeIcons;
  QHash<QString,QIcon> *folderIcons;
  QCache<QString,QIcon> *icons;
public slots:
  void notifyChange();
  void notifyProcess(int eventID);
  void eventTimeout();
  void addWatcher(myModelItem* path);
  void clearCutItems();
  void clearIconCache();
  void forceRefresh();
signals:
  void dragDropPaste(const QMimeData *data, QString newPath,
                     Common::DragMode mode = Common::DM_UNKNOWN);
  void thumbUpdate(const QString &path);
  void reloadDir(const QString &path);
  void aboutToRemoveItem(const QString &path); // it is gone from disk
protected:
  QVariant data(const QModelIndex & index, int role) const;
  QVariant headerData(int section, Qt::Orientation orientation, int role) const;
  bool setData(const QModelIndex & index, const QVariant & value,
               int role = Qt::EditRole);
  int columnCount(const QModelIndex &parent) const;
  Qt::ItemFlags flags(const QModelIndex &index) const;
  QVariant findIcon(myModelItem *item) const;
  QVariant findMimeIcon(myModelItem *item) const;
private:
  bool realMimeTypes;
  bool fileColors; // "Colors on file names" setting, cached (used in data())
  bool showThumbs = false;
  bool thumbsLoaded = false;  // thumbs.cache was read
  bool thumbsChanged = false; // there are thumbnails not in thumbs.cache
  QSet<QString> thumbsStale;   // files changed since their thumbnail was made
  QSet<QString> thumbsPending; // files being handled by a worker
  QList<QFuture<void>> thumbsWorkers;
  std::atomic_bool thumbsStop{false};
  void makeThumbs(const QStringList &files, const QString &folder, bool update);

  QPalette colors;
  QStringList cutItems;
  QHash<QString,QString> *mimeGlob;
  QHash<QString,QString> *mimeGeneric;
  QHash<QString,QByteArray> *thumbs;

  myModelItem* rootItem;
  MimeUtils* mimeUtilsPtr;
  QString currentRootPath;
  QFileIconProvider* iconFactory;

  int inotifyFD;
  QSocketNotifier *notifier;
  QHash<int, QString> watchers;
  QTimer eventTimer;
  int lastEventID = -1;
  QHash<int, QSet<QString>> changedNames; // names in the events of each watch
  void removeWatchers(const QString &path);

  // folder that holds the ".." entry (the current folder), and the folders
  // of the other file views, which have one too
  QString dotDotFolder;
  QStringList shownFolders;
  void setDotDot(myModelItem *folder);
  void addDotDot(myModelItem *folder);

  void removeDotDot(myModelItem *folder);
};

#endif // MYMODEL_H
