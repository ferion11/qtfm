
#include <QSortFilterProxyModel>
#include <QModelIndex>
#include <QRegularExpression>

//---------------------------------------------------------------------------------
// Subclass QSortFilterProxyModel and override 'filterAcceptsRow' to only show
// directories in tree and not files.
//---------------------------------------------------------------------------------
class mainTreeFilterProxyModel : public QSortFilterProxyModel
{
public:
    // Folders that must be in the tree although they are hidden, or inside a
    // hidden one, when hidden files are not shown (e.g. the trash folder,
    // ~/.local/share/Trash, opened from its bookmark).
    void addRevealedPath(const QString &path);
    // only this one from now on
    void setRevealedPath(const QString &path);
protected:
    virtual bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const;
private:
    void setRevealedPaths(const QStringList &paths);
    QStringList revealedPaths;
};


//---------------------------------------------------------------------------------
// Subclass QSortFilterProxyModel and override 'lessThan' for sorting in list/details views
//---------------------------------------------------------------------------------
class viewsSortProxyModel : public QSortFilterProxyModel
{
public:
    // show the ".." entry of the current folder (shown by default, in the
    // detail, list and icon views)
    void setShowDotDot(bool show);
    // folder this proxy shows as the root of its views: only its ".." is
    // shown (another view can show a subfolder, which has a ".." of its
    // own). Empty: any ".." is shown.
    void setDotDotRoot(const QString &rootPath);
    // show only the items whose name contains text, or matches it when it
    // is a wildcard pattern (*.pdf); folders too when filterDirs is true.
    // Only the items inside rootPath (the current folder) are filtered.
    // An empty text removes the filter.
    void setNameFilter(const QString &text, bool filterDirs, const QString &rootPath);
protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const;
private:
    bool showDotDot = true;
    QString dotDotRoot;


    bool nameFilterActive = false;
    bool nameFilterDirs = false;
    QRegularExpression nameFilter;
    QString nameFilterRoot;
};
