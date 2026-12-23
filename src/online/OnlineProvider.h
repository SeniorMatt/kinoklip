// SPDX-License-Identifier: GPL-3.0-or-later
// One class per free stock service (spec 295): where to search, which hosts it may use and how
// to read its answers. No networking here (OnlineTransfer). The split of a generic resource
// widget from per-service search/parse code follows Kdenlive's Online Resources
// (src/onlineresources/providermodel.cpp, GPL), which describes its services in JSON files; we
// use classes, so that the host allow-list is compiled in. docs/notes/online-resources.md has
// what each service allows.
#pragma once

#include "online/OnlineMedia.h"

#include <QHash>
#include <QList>
#include <QPair>

#include <utility>

namespace kk::online {

struct Filter
{
    QString id; ///< key in Query::filters
    QString label;
    QVector<QPair<QString, QString>> options; ///< value, label; the first ("" value) is "Any"
    QString unset = {}; ///< what the "" choice is called; empty = "<label>: Any"
};

struct Query
{
    Kind kind = Kind::Photo;
    QString text;
    int page = 1; ///< 1-based
    QHash<QString, QString> filters;
};

struct SearchPage
{
    QVector<Result> results;
    bool hasMore = false;
    QString error; ///< a sentence for the user; empty = the answer was understood
    bool busy = false; ///< the error is a short overload: the same search may work in a second
};

class Provider
{
public:
    virtual ~Provider() = default;
    [[nodiscard]] virtual QString id() const = 0;
    [[nodiscard]] virtual QString name() const = 0;
    [[nodiscard]] virtual QUrl homepage() const = 0;
    [[nodiscard]] virtual QVector<Kind> kinds() const = 0;
    [[nodiscard]] virtual bool needsKey() const { return false; }
    [[nodiscard]] virtual QVector<Filter> filters(Kind kind) const = 0;
    [[nodiscard]] virtual QUrl searchUrl(const Query& query) const = 0;
    /// The host the key (if any) is sent to.
    [[nodiscard]] virtual QString apiHost() const = 0;
    [[nodiscard]] virtual SearchPage parse(const QByteArray& json, const Query& query) const = 0;

    /// True for https addresses of this service's hosts (and of the test server).
    [[nodiscard]] bool allows(const QUrl& url) const;
    /// @p text as a URL if allows() it, else an empty URL.
    [[nodiscard]] QUrl checkedUrl(const QString& text) const;

protected:
    [[nodiscard]] virtual bool allowsHost(const QString& host) const = 0;
    /// https://<apiHost><path>, or the test server's address with that path.
    [[nodiscard]] QUrl apiUrl(const QString& path) const;
};

/// Every provider, in the order the service list shows them.
[[nodiscard]] const QVector<const Provider*>& providers();
/// nullptr for an unknown id.
[[nodiscard]] const Provider* provider(const QString& id);

/// Tests: every provider talks to @p base (http://127.0.0.1:port) and accepts its addresses.
void setTestServer(const QUrl& base);

} // namespace kk::online
