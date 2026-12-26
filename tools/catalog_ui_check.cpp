// Production QML and native firmware adapter, isolated fixture/account/files only.
#include "client.h"
#include "device.h"
#include "check_wait.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QQuickItem>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QEventLoop>
#include <QTimer>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QImage>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJSValue>
#include <cstdio>
#include <cstdlib>
#include <inkview.h>

static void require(bool ok, const char *label) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", label); std::fflush(stdout);
    if (!ok) std::exit(1);
}
static void settle(int ms = 250) {
    QEventLoop loop; QTimer::singleShot(ms, &loop, &QEventLoop::quit); loop.exec();
}
static bool wait(Client &client, const std::function<void()> &action) {
    const bool ok = waitForClient(client, action);
    if (!ok) std::fprintf(stderr, "%s\n", qPrintable(client.status()));
    settle();
    return ok;
}

int main(int argc, char **argv) {
    qputenv("QT_PLUGIN_PATH", "/ebrmain/plugins"); qputenv("QT_QPA_PLATFORM", "pocketbook2");
    QCoreApplication::setSetuidAllowed(true);
    const auto screen = setupDevice();
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv); QGuiApplication::setFont(QFont(deviceFont()));
    ProgressCacheScope progressCaches;
    QTranslator russian;
    require(russian.load(":/translations/bookorbit_ru.qm"), "Russian translation catalog loaded");
    app.installTranslator(&russian);
    QLocale::setDefault(QLocale("ru"));
    require(argc >= 3 && !screen.isEmpty(), "isolated UI check initialized");
    const QString root = QString::fromLocal8Bit(argv[1]);
    QFile fault(QString::fromLocal8Bit(argv[2]));
    auto setFault = [&](const QByteArray &mode) {
        require(fault.open(QIODevice::WriteOnly) && fault.write(mode) == mode.size(), "set fixture mode");
        fault.close();
    };
    setFault("features");
    Client client(QUrl("http://host.containers.internal:8766"), root, nullptr, false); require(waitForLibrary(client),"registry snapshot loaded");
    const QString destination = "/mnt/ext1/books/BookOrbit/"+QFileInfo(root).fileName();
    require(QDir().mkpath(destination) && client.setDownloadDirectory(destination), "isolated native download destination");
    QQmlApplicationEngine engine; engine.addImportPath("/ebrmain/qml");
    int warnings = 0;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app, [&](const QList<QQmlError> &errors) {
        for (const auto &error : errors) { ++warnings; std::fprintf(stderr, "%s\n", qPrintable(error.toString())); }
    });
    engine.rootContext()->setContextProperty("client", &client);
    engine.rootContext()->setContextProperty("screenWidth", screen.width());
    engine.rootContext()->setContextProperty("screenHeight", screen.height());
    engine.load(QUrl("qrc:/Main.qml"));
    require(!engine.rootObjects().isEmpty(), "production QML creates the window");
    auto window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    require(window != nullptr, "native QQuickWindow available");
    std::function<QQuickItem *(QQuickItem *, const QString &)> findItem = [&](QQuickItem *parent, const QString &name) -> QQuickItem * {
        if (!parent) return nullptr;
        if (parent->objectName() == name) return parent;
        for (auto child : parent->childItems()) if (auto found = findItem(child, name)) return found;
        return nullptr;
    };
    auto tap = [&](const char *name, double x = 0.5, double y = 0.5) {
        settle(40);
        auto item = findItem(window->contentItem(), QString::fromLatin1(name));
        require(item && item->isVisible() && item->isEnabled(), name);
        const auto point = item->mapToScene(QPointF(item->width()*x, item->height()*y));
        require(point.x() >= 0 && point.x() < window->width() && point.y() >= 0 && point.y() < window->height(), "touch target is inside viewport");
        QMouseEvent press(QEvent::MouseButtonPress, point, point, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, point, point, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &release);
    };
    auto capture = [&](const char *name) {
        settle(400);
        require(window->grabWindow().save(root+"/"+QString::fromLatin1(name)+".png"), name);
    };
    auto item = [&](const char *name) { return findItem(window->contentItem(), QString::fromLatin1(name)); };
    auto control = [&](const char *name) {
        auto result = item(name);
        if (!result) require(false, name);
        return result;
    };
    auto visible = [&](const char *name) {
        const auto control = item(name);
        return control && control->isVisible();
    };
    auto pressKey = [&](Qt::Key code) {
        QKeyEvent press(QEvent::KeyPress, code, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QKeyEvent release(QEvent::KeyRelease, code, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &release);
        settle();
    };
    auto reveal = [&](const char *scrollName, const char *targetName) {
        auto scroll=control(scrollName);
        auto flick=qvariant_cast<QObject *>(scroll->property("contentItem"));
        auto viewport=qobject_cast<QQuickItem *>(flick);
        require(viewport!=nullptr, "scroll viewport available");
        const double y=control(targetName)->mapToItem(viewport,QPointF()).y();
        const double next=flick->property("contentY").toDouble()+y-20*screen.width()/600.0;
        flick->setProperty("contentY",qMax(0.0,qMin(next,flick->property("contentHeight").toDouble()-viewport->height())));
        settle();
    };
    if (qEnvironmentVariableIsSet("BOOKORBIT_CHECK_CATALOG")) {
        require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }) &&
                client.total() == 23 && visible("catalogRange"), "U01 start with a full page");
        const auto range = [&] { return control("catalogRange")->property("text").toString(); };
        const auto oldRange = range();
        const auto previous = client.books();
        for (const auto *invalid : {"page_bad_duplicate", "page_bad_fraction"}) {
            setFault(invalid);
            require(!wait(client, [&] { tap("searchButton"); }) && visible("operationMessage") &&
                    range() == oldRange && client.books() == previous, "U01 invalid pages leave the list and range intact");
        }
        setFault("page_shrink");
        control("catalog")->setProperty("contentY", 100000);
        settle();
        require(wait(client, [&] { tap("nextPage"); }) && client.page() == 0 &&
                control("catalog")->property("count").toInt() == 2 && range() == "Книги 1–2 из 2",
                "U01 a shrinking catalog returns to a valid range on the last page");
        capture("catalog-shrink");
        setFault("features");
        const auto checkSearch = [&](int limit, const char *frame) {
            const auto field = control("searchField");
            const auto applied = [&] { return client.offlineOnly() ? client.localQuery() : client.catalogQuery(); };
            const auto submit = [&](const char *action) {
                if (!client.offlineOnly()) return wait(client, [&] { tap(action); });
                tap(action);
                settle();
                return true;
            };
            const QString previousFilter = QStringLiteral("Книга");
            field->setProperty("text", previousFilter);
            require(submit("searchButton") && applied() == previousFilter && client.searchLimit() == limit,
                    "U02 apply a short filter in the current view");
            const auto exact = QString(limit - 2, 'x') + QStringLiteral("📚");
            const auto draft = exact + 'y';
            field->setProperty("text", "");
            require(QMetaObject::invokeMethod(field, "insert", Q_ARG(int, 0), Q_ARG(QString, draft)),
                    "U02 insert the entire oversized UTF-16 draft into the text field");
            settle();
            const auto notice = control("searchLimitNotice")->property("text").toString();
            require(visible("searchLimitNotice") && notice.contains(QString::number(limit)) &&
                    notice.contains(previousFilter), "U02 show the limit and applied filter before submitting");
            bool completed = false;
            const bool ok = waitForClient(client, [&] { tap("searchButton"); }, &completed);
            settle();
            require(completed && !ok && client.status().contains(QString::number(limit)) &&
                    field->property("text").toString() == draft && applied() == previousFilter &&
                    visible("searchLimitNotice"), "U02 rejection preserves the whole editable draft and existing filter");
            capture(frame);
            field->setProperty("text", exact);
            require(!visible("searchLimitNotice") && submit("searchButton") && applied() == exact,
                    "U02 accept a surrogate pair at the end of the exact limit");
            require(submit("clearSearch") && applied().isEmpty() && field->property("text").toString().isEmpty() &&
                    !visible("searchLimitNotice"), "U02 clear both the draft and applied filter");
        };
        checkSearch(200, "catalog-query-limit");
        require(wait(client, [&] { client.openCollection(12, "Общая библиотека"); }) &&
                client.collectionId() == 12, "U02 open a collection for its independent search limit");
        checkSearch(500, "collection-query-limit");
        tap("downloadsTab"); settle();
        require(client.offlineOnly(), "U02 open Downloads for local search");
        checkSearch(500, "local-query-limit");
        require(warnings == 0, "U01/U02 no QML warnings");
        require(wait(client, [&] { client.showDownloaded(false); }) &&
                wait(client, [&] { client.showDetail(1); }), "F03 open the original catalog card");
        client.selectFile(101);
        reveal("detailScroll", "downloadButton");
        require(wait(client, [&] { tap("downloadButton"); }) && waitForMaintenance(client),
                "F03 download an EPUB before the server merges books");
        auto &registry = ClientWorkerCheck::registry(client);
        const auto oldFile = registry.recordFile("101", registry.record("101"));
        setFault("book_merged_changed");
        require(!wait(client, [&] { client.refreshDetail(); }) && visible("downloadMergedEdition") &&
                !visible("redownloadButton") && !visible("retryOperation") && visible("operationMessage") &&
                !visible("fileCheckResult") && control("downloadMergedEdition")->isEnabled(),
                "F03 a changed merged book offers a separate edition");
        reveal("detailScroll", "downloadButton");
        capture("merged-download");
        reveal("detailScroll", "downloadMergedEdition");
        require(wait(client, [&] { tap("downloadMergedEdition"); }) && waitForMaintenance(client) &&
                client.detail()["bookId"].toInt() == 77 && !visible("downloadMergedEdition") &&
                visible("readArchivedEdition-1") && control("readArchivedEdition-1")->isEnabled() &&
                registry.recordFile("101", registry.record("101")) != oldFile && QFile::exists(oldFile),
                "F03 touch downloads the new copy and keeps access to the previous edition");
        reveal("detailScroll", "downloadButton");
        capture("merged-archive");
        require(warnings == 0, "F03 no QML warnings when switching editions");
        return 0;
    }
    if (qEnvironmentVariableIsSet("BOOKORBIT_CHECK_PDF")) {
        require(wait(client, [&] { client.login(client.server(), "demo", "demo"); }) &&
                wait(client, [&] { client.showDetail(1); }), "F01 open an isolated multi-format book");
        client.selectFile(201);
        reveal("detailScroll", "downloadButton");
        require(wait(client, [&] { tap("downloadButton"); }) && waitForMaintenance(client) &&
                !visible("openPdfBackup"), "F01 the first PDF download has no backup action");
        const auto original = client.localFile(0);
        auto &registry = ClientWorkerCheck::registry(client);
        const auto backup = [&] { return registry.recordFile("201", registry.record("201")["previousPdf"].toObject()); };
        const auto change = [&](const char *mode) {
            setFault(mode);
            require(!wait(client, [&] { client.verifyLibrary(); }) && client.detail()["remoteFileChanged"].toBool() &&
                    visible("redownloadButton"), "F01 full verification offers to replace the changed PDF");
        };
        change("pdf_revised");
        reveal("detailScroll", "redownloadButton");
        require(wait(client, [&] { tap("redownloadButton"); }) && waitForMaintenance(client) &&
                backup() == original && visible("openPdfBackup") && control("openPdfBackup")->isEnabled() &&
                control("openPdfBackup")->property("text").toString() == "Открыть резервную копию PDF" &&
                !visible("replacePdfBackup"), "F01 the card offers the original PDF independently of another download");
        const auto current = client.localFile(0);
        change("pdf_updated");
        reveal("detailScroll", "openPdfBackup");
        const auto checked = [&] { return control("replacePdfBackup")->property("checked").toBool(); };
        require(visible("replacePdfBackup") && !checked(), "F01 the existing backup is protected by default");
        capture("pdf-backup");
        tap("replacePdfBackup"); settle();
        require(checked(), "F01 touch enables replacement of the PDF backup");
        client.selectFile(101); settle();
        require(!visible("openPdfBackup") && !visible("replacePdfBackup"),
                "F01 no backup controls are offered for another edition");
        client.selectFile(201); settle();
        reveal("detailScroll", "openPdfBackup");
        require(!checked(), "F01 changing editions clears the previous confirmation");
        tap("replacePdfBackup"); settle();
        capture("pdf-replace");
        reveal("detailScroll", "redownloadButton");
        require(checked() && wait(client, [&] { tap("redownloadButton"); }) && waitForMaintenance(client) &&
                client.localFile(0) != current && backup() == current && QFile::exists(current) &&
                visible("openPdfBackup") && !visible("replacePdfBackup"),
                "F01 only the explicitly confirmed copy becomes the new backup");
        // Opening the book transfers focus to the stock reader. Do this last.
        const auto active = client.localFile(0);
        reveal("detailScroll", "openPdfBackup");
        require(waitUntil([&] { return readerBookIndexed(current) && readerBookIndexed(active); }) &&
                readerFileState(current) == ReaderFileState::Closed, "F01 the scanner registered both PDF paths");
        require(wait(client, [&] { tap("openPdfBackup"); }) &&
                waitUntil([&] { return readerFileState(current) == ReaderFileState::Open; }) &&
                readerFileState(active) == ReaderFileState::Closed && client.localFile(0) == active &&
                backup() == current, "F01 the stock reader opens the backup and leaves the active download intact");
        require(warnings == 0, "F01 PDF controls produced no QML warnings");
        return 0;
    }
    require(!client.offlineOnly() && visible("catalog") && visible("loginButton"), "first launch opens Catalog with header sign-in");
    capture("first-launch");
    tap("navigationButton"); settle();
    require(visible("connectButton") && !visible("passwordField"), "gear opens general settings");
    tap("loginButton"); settle();
    require(visible("passwordField") && !visible("connectButton"), "settings header sign-in opens the form directly");
    tap("navigationButton"); settle();
    require(visible("connectButton") && !visible("passwordField"), "back from sign-in restores general settings");
    tap("navigationButton"); settle();
    tap("loginButton"); settle();
    require(visible("passwordField") && control("serverField")->property("text").toString() == client.server(), "Catalog header sign-in opens the prefilled connection form in one tap");
    capture("first-login-form");
    control("passwordField")->setProperty("text", "ui-test-only");
    tap("navigationButton"); settle();
    require(!client.offlineOnly() && visible("catalog") && !visible("passwordField"),
            "back from sign-in restores Catalog");
    tap("downloadsTab"); settle();
    tap("loginButton"); settle();
    require(visible("passwordField") && control("passwordField")->property("text").toString().isEmpty(), "Downloads header sign-in opens a new form with the previous password cleared");
    tap("navigationButton"); settle();
    require(client.offlineOnly() && visible("catalog") && !visible("passwordField"), "back from sign-in restores Downloads");
    tap("collectionsTab"); settle();
    tap("loginButton"); settle();
    require(visible("passwordField"), "Collections header sign-in opens the form directly");
    tap("navigationButton"); settle();
    require(client.collectionsView() && !visible("passwordField"), "back from sign-in restores Collections");
    tap("loginButton"); settle();
    control("usernameField")->setProperty("text", "demo");
    control("passwordField")->setProperty("text", "demo");
    require(wait(client, [&] { tap("loginButton"); }) && client.authenticated() && !client.offlineOnly() && !client.collectionsView() &&
            client.collectionId() == 0 && client.total() == 23 && visible("catalog") && !visible("passwordField"),
            "first sign-in submits the form and opens the full catalog");
    capture("catalog");
    require(!visible("loginButton") && control("syncButton")->isEnabled(), "active authorization hides login and enables sync");
    require(control("reading-1")->property("text").toString() == "В BookOrbit: читаю · 37,5 %", "catalog shows reading progress");
    require(control("reading-2")->property("text").toString() == "В BookOrbit: прочитано", "finished books show status without percentage");
    require(control("reading-3")->property("text").toString() == "В BookOrbit: читаю", "invalid progress has no fabricated percentage");
    for (const auto name : {"syncButtonIcon", "navigationButtonIcon", "exitButtonIcon", "bookAction-1Icon", "listViewButtonIcon", "coverViewButtonIcon"})
        require(item(name) && item(name)->property("status").toInt() == 1, "SVG icon loaded by native Qt image plugin");
    require(control("nextPage")->width() >= 100*screen.width()/600.0 &&
            control("previousPage")->width() == control("nextPage")->width(), "pagination buttons have equal generous width");
    for (int i=1; i<=3; ++i) {
        const auto row = findItem(window->contentItem(), "book-"+QString::number(i));
        const auto action = findItem(row, "bookAction-"+QString::number(i));
        require(action && action->mapToItem(row, QPointF(0, action->height())).y() <= row->height()-8*screen.width()/600.0,
                "download button stays above separator including a two-line title");
        const auto cover = findItem(row, "cover-"+QString::number(i));
        const auto title = findItem(row, "title-"+QString::number(i));
        require(qAbs(cover->mapToItem(row, QPointF()).y()-title->mapToItem(row, QPointF()).y()) < 1,
                "cover and title share the same top edge for every row");
        require(qAbs(action->mapToItem(row, QPointF(0,action->height())).y()-cover->mapToItem(row, QPointF(0,cover->height())).y()) < 1,
                "download action aligns with bottom of cover block");
    }
    require(!visible("author-2") &&
            qAbs(control("reading-2")->mapToScene(QPointF()).y()-control("title-2")->mapToScene(QPointF(0,control("title-2")->height())).y()-4*screen.width()/600.0) < 1,
            "missing author leaves only normal spacing between title and status");
    const auto first = item("book-1"), second = item("book-2");
    const QImage frame = window->grabWindow();
    int separators = 0; bool previousLine = false;
    for (int y=int(first->mapToScene(QPointF(0, first->height())).y())-3; y<=int(second->mapToScene(QPointF()).y())+3; ++y) {
        int dark = 0, left = int(first->mapToScene(QPointF()).x())+5, right = left+int(first->width())-10;
        for (int x=left; x<right; ++x) if (qGray(frame.pixel(x,y)) < 220) ++dark;
        const bool line = dark > (right-left)*0.95;
        if (line && !previousLine) ++separators;
        previousLine = line;
    }
    require(separators == 1, "rendered gap between first two books has exactly one separator");
    require(control("syncButton")->mapToScene(QPointF()).x() < control("navigationButton")->mapToScene(QPointF()).x(), "sync icon precedes settings in header");
    tap("syncButton"); settle();
    require(visible("syncList") && !client.busy(), "header sync icon opens synchronization screen without starting exchange");
    tap("navigationButton"); settle();
    tap("navigationButton"); settle();
    require(control("diagnosticPath")->property("text").toString() == client.diagnosticLogPath(), "log hint contains only path");
    require(qAbs(control("connectButton")->width()-control("logoutButton")->width()) < 1 &&
            qAbs(control("connectButton")->mapToScene(QPointF()).y()-control("logoutButton")->mapToScene(QPointF()).y()) < 1,
            "connect and logout occupy equal widths in one row");
    capture("settings");
    const QString previousDirectory = client.downloadDirectory();
    reveal("settingsScroll", "chooseFolder");
    tap("chooseFolder"); settle();
    const auto model = control("folderList")->property("model");
    const auto directories = model.metaType() == QMetaType::fromType<QJSValue>() ? model.value<QJSValue>().toVariant().toList() : model.toList();
    int booksRow = -1;
    for (int i = 0; i < directories.size(); ++i) {
        if (directories[i].toMap().value("name") == "books") booksRow = i;
    }
    require(booksRow >= 0 && QMetaObject::invokeMethod(control("folderList"), "positionViewAtIndex",
            Q_ARG(int, booksRow), Q_ARG(int, 0)), "show the fixture's books directory");
    settle(); tap("folder-books"); settle();
    require(visible("parentFolder") && control("parentFolder")->isEnabled(), "folder chooser enters books");
    pressKey(Qt::Key_Escape);
    require(visible("settingsScroll") && !visible("folderList") && client.downloadDirectory() == previousDirectory,
            "hardware Back from a nested folder restores settings without applying the choice");
    require(QMetaObject::invokeMethod(window,"connectionForm",Q_ARG(QVariant,false)), "open current connection form"); settle();
    require(!visible("loginButton"), "current authenticated connection does not offer redundant login");
    tap("navigationButton"); settle(); tap("addConnection"); settle();
    require(visible("loginButton"), "a different connection still offers login");
    control("passwordField")->setProperty("text", "ui-test-only"); settle();
    require(control("passwordField")->property("displayText") != control("passwordField")->property("text"), "password starts masked");
    tap("showPassword"); settle();
    require(control("passwordField")->property("displayText") == control("passwordField")->property("text"), "show-password switch reveals entered text");
    tap("showPassword"); settle();
    require(control("passwordField")->property("displayText") != control("passwordField")->property("text"), "show-password switch masks text again");
    tap("showPassword"); tap("navigationButton"); settle(); tap("addConnection"); settle();
    require(control("passwordField")->property("text").toString().isEmpty() && !control("showPassword")->property("checked").toBool(), "reopening connection form clears password and resets visibility");
    require(control("loginButton")->parentItem() == item("header") && !visible("loginButtonIcon"),
            "connection submit is a text button in the header");
    capture("connection"); tap("navigationButton"); tap("navigationButton"); settle();
    control(window->property("coverGrid").toBool() ? "coverCatalog" : "catalog")->setProperty("contentY", 100000); settle();
    require(wait(client, [&] { tap("nextPage"); }) && client.page() == 1, "wide next-page button works");
    control(window->property("coverGrid").toBool() ? "coverCatalog" : "catalog")->setProperty("contentY", 0); settle();
    require(wait(client, [&] { tap("previousPage"); }) && client.page() == 0, "wide previous-page button works");
    require(control("catalog")->property("contentY").toDouble()>0,"previous portion opens at its end");
    control("catalog")->setProperty("contentY",0); settle();
    for (const auto point : {QPointF(0.05,0.4), QPointF(0.5,0.15), QPointF(0.5,0.42), QPointF(0.6,0.92)}) {
        require(wait(client, [&] { tap("book-1", point.x(), point.y()); }), "cover title author and blank row area open details");
        require(control("detailReading")->property("text").toString() == "В BookOrbit: читаю · 37,5 %", "details keep catalog percentage beside author");
        tap("navigationButton"); settle();
    }
    require(control("listViewButton")->property("checked").toBool() && !control("coverViewButton")->property("checked").toBool(), "list segment starts selected");
    tap("listViewButton"); settle();
    require(!window->property("coverGrid").toBool() && control("listViewButton")->property("checked").toBool(), "tapping selected list keeps list mode");
    auto positionAt = [&](const char *view, int row) {
        require(QMetaObject::invokeMethod(control(view), "positionViewAtIndex", Q_ARG(int, row), Q_ARG(int, 0)),
                "position the active view at a known book");
        settle();
    };
    auto bookTop = [&](const char *viewName, const char *bookName) {
        auto view = control(viewName);
        auto book = control(bookName);
        const auto bounds = book->mapRectToItem(view, book->boundingRect());
        require(bounds.intersects(view->boundingRect()), "anchor book is inside the active viewport");
        return bounds.top();
    };
    positionAt("catalog", 3);
    const double listBookTop = bookTop("catalog", "book-4");
    require(control("catalog")->property("contentY").toDouble() > 0, "list anchor is below the first row before changing mode");
    tap("coverViewButton"); settle();
    const auto anchoredTile = control("gridBook-4");
    const auto tileBounds = anchoredTile->mapRectToItem(control("coverCatalog"), anchoredTile->boundingRect());
    require(tileBounds.intersects(control("coverCatalog")->boundingRect()), "first grid view retains the list's anchor book in its viewport");
    positionAt("coverCatalog", 0);
    require(control("coverViewButton")->property("checked").toBool() && !control("listViewButton")->property("checked").toBool(), "cover segment becomes the only selected option");
    tap("coverViewButton"); settle();
    require(window->property("coverGrid").toBool() && control("coverViewButton")->property("checked").toBool(), "tapping selected covers keeps grid mode");
    require(window->property("coverGrid").toBool() && visible("coverCatalog") && !item("catalog"), "toggle creates only the cover grid");
    require(control("coverCatalog")->property("count").toInt() == client.books().size() && client.page() == 0, "grid uses current catalog page");
    require(qAbs(control("gridBook-1")->y()-control("gridBook-3")->y()) < 1 && control("gridBook-4")->y() > control("gridBook-1")->y(), "grid lays out three books per row");
    require(control("gridCover-1")->property("status").toInt() == 1 && visible("gridPlaceholder-4"), "grid renders cached cover and missing-cover fallback");
    capture("cover-grid");
    require(wait(client, [&] { tap("gridBook-1"); }) && client.detailVisible(), "cover tap opens existing book details");
    tap("navigationButton"); settle();
    require(visible("coverCatalog") && window->property("coverGrid").toBool(), "back from book keeps grid mode");
    pressKey(Qt::Key_PageDown);
    require(control("coverCatalog")->property("contentY").toDouble() > 0, "page scrolling targets grid");
    control("coverCatalog")->setProperty("contentY", 270*screen.width()/600.0); settle();
    const double gridBookTop = bookTop("coverCatalog", "gridBook-4");
    require(wait(client, [&] { tap("gridBook-4"); }), "scrolled cover tap opens correct book");
    require(client.detail()["bookId"].toInt() == 4, "grid delegates retain correct book identity");
    tap("navigationButton"); settle();
    require(qAbs(bookTop("coverCatalog", "gridBook-4") - gridBookTop) < 1, "back restores grid scroll offset");
    tap("listViewButton"); settle();
    require(qAbs(bookTop("catalog", "book-4") - listBookTop) < 1,
            "returning to the list restores its own anchor");
    tap("coverViewButton"); settle();
    require(qAbs(bookTop("coverCatalog", "gridBook-4") - gridBookTop) < 1,
            "returning to the grid restores its independent anchor");
    control(window->property("coverGrid").toBool() ? "coverCatalog" : "catalog")->setProperty("contentY", 100000); settle();
    require(wait(client, [&] { tap("nextPage"); }) && client.page() == 1 && visible("coverCatalog"), "pagination keeps cover grid mode");
    control(window->property("coverGrid").toBool() ? "coverCatalog" : "catalog")->setProperty("contentY", 0); settle();
    require(wait(client, [&] { tap("previousPage"); }) && client.page() == 0, "grid previous page works");
    control("coverCatalog")->setProperty("contentY",0); settle();
    const QString longQuery(201, QChar('x'));
    control("searchField")->setProperty("text", longQuery);
    bool limitReported = false;
    const bool submitted = waitForClient(client, [&] { tap("searchButton"); }, &limitReported);
    settle();
    require(limitReported && !submitted && client.status() == uiMessage("catalog_query_too_long").text() &&
            control("searchField")->property("text").toString() == longQuery,
            "a rejected catalog query keeps all 201 characters available for editing");
    control("searchField")->setProperty("text", "grid-no-such-book");
    require(wait(client, [&] { tap("searchButton"); }) && client.total() == 0 && !visible("coverCatalog") && visible("catalog"), "empty grid search uses existing empty-state message");
    control("searchField")->setProperty("text", "");
    require(wait(client, [&] { tap("searchButton"); }) && visible("coverCatalog"), "clearing search restores cover grid");
    tap("listViewButton"); settle();
    require(control("listViewButton")->property("checked").toBool() && !control("coverViewButton")->property("checked").toBool(), "list segment restores exclusive selection");
    capture("list-switch");
    require(!window->property("coverGrid").toBool() && visible("catalog") && !item("coverCatalog"), "toggle restores only the original list");
    positionAt("catalog", 0);
    require(wait(client, [&] { tap("bookAction-2"); }), "row download icon downloads single-format book");
    require(!client.detailVisible() && client.books()[1].toMap()["downloaded"].toBool(), "nested download action does not open row details");
    require(control("bookAction-2")->property("text").toString() == "Читать" &&
            control("reading-2")->property("text").toString() == "В BookOrbit: прочитано", "Russian reading action and completed status have distinct labels");
    control("catalog")->setProperty("contentY", 140); settle();
    const double pdfBookTop = bookTop("catalog", "book-2");
    require(wait(client, [&] { tap("book-2"); }), "touch opens PDF-only book details");
    capture("pdf-only"); tap("navigationButton"); settle();
    require(!client.detailVisible() && qAbs(bookTop("catalog", "book-2") - pdfBookTop) < 1, "back restores list position");
    control("catalog")->setProperty("contentY", 0); settle();
    control("searchField")->setProperty("text", "Очень ДЛИННОЕ");
    require(wait(client, [&] { tap("searchButton"); }) && client.catalogQuery() == "Очень ДЛИННОЕ" &&
            client.total() == 1 && control("catalog")->property("count").toInt() == 1, "catalog search shows the single matching book");
    capture("catalog-filtered");
    tap("downloadsTab"); settle();
    require(client.offlineOnly() && control("searchField")->property("text").toString().isEmpty(), "Downloads starts with its independent search field");
    tap("catalogTab"); settle();
    require(!client.offlineOnly() && client.page() == 0 && client.total() == 1 && control("catalog")->property("count").toInt() == 1 &&
            client.catalogQuery() == "Очень ДЛИННОЕ" && control("searchField")->property("text").toString() == client.catalogQuery(),
            "returning from Downloads restores the catalog search and its results");
    capture("catalog-return");
    require(wait(client, [&] { tap("clearSearch"); }) && client.total() == 23 && client.catalogQuery().isEmpty(), "clearing the restored search fetches the full catalog");
    require(wait(client, [&] { tap("book-1"); }), "touch opens full metadata"); capture("details");
    require(qAbs(control("detailCoverFrame")->width() - 180*screen.width()/600.0) < 1, "detail cover uses enlarged reference proportions");
    require(qAbs(control("detailCoverFrame")->mapToScene(QPointF()).y()-control("detailTitle")->mapToScene(QPointF()).y()) < 1, "detail cover and title align at top");
    require(control("downloadButton")->mapToScene(QPointF()).x() > control("detailCoverFrame")->mapToScene(QPointF(control("detailCoverFrame")->width(),0)).x(), "primary action stays beside cover");
    const auto edition = item("detailEdition");
    const auto editionText = edition->property("text").toString();
    require(edition->isVisible() && editionText.contains("240 стр.") && editionText.contains("Научная фантастика") &&
        !editionText.contains(client.detail()["title"].toString()) && !editionText.contains(client.detail()["author"].toString()) &&
        edition->parentItem() == control("detailTitle")->parentItem() && !item("editionToggle"), "edition metadata is visible beside cover without duplicate title, author or expansion button");
    require(control("detailReading")->property("horizontalAlignment").toInt() == Qt::AlignLeft &&
        control("detailDownloadState")->property("horizontalAlignment").toInt() == Qt::AlignLeft &&
        qAbs(control("detailReading")->mapToScene(QPointF()).x()-control("detailDownloadState")->mapToScene(QPointF()).x()) < 1, "reading and download status share the left edge");
    require(visible("detailProgress") && control("detailProgress")->property("value").toDouble() == 37.5, "detail bar uses server percentage");
    require(control("detailDescription")->mapToScene(QPointF()).y() >= control("downloadButton")->mapToScene(QPointF(0,control("downloadButton")->height())).y(), "description follows hero without overlap");
    require(!visible("descriptionToggle"), "short description does not show redundant expansion action");
    setFault("rating_half");
    require(wait(client, [&] { client.refreshDetail(); }) &&
            control("detailEdition")->property("text").toString().contains("4,5 / 5"),
            "Russian details display the exact half star instead of the rounded rating");
    setFault("rating_whole");
    require(wait(client, [&] { client.refreshDetail(); }) &&
            control("detailEdition")->property("text").toString().contains("3 / 5"),
            "the whole rating replaces the exact score");
    setFault("rating_clear");
    require(wait(client, [&] { client.refreshDetail(); }) &&
            !control("detailEdition")->property("text").toString().contains(" / 5"),
            "the cleared rating disappears from details");
    setFault("book_file_policy_fraction");
    require(wait(client,[&] { client.refreshDetail(); }), "refresh the card with a fractional file size");
    reveal("detailScroll", "editionAvailability");
    require(visible("editionAvailability") && control("editionAvailability")->property("text").toString() ==
            QStringLiteral("BookOrbit вернул некорректные сведения о файле.") &&
            visible("downloadButton") && !control("downloadButton")->isEnabled(),
            "PB634 card explains invalid size metadata and disables download");
    setFault("features");
    require(wait(client,[&] { client.refreshDetail(); }), "restore the multi-format card after invalid size metadata");
    reveal("detailScroll", "formatButton");
    tap("formatButton"); settle(); capture("formats");
    require(!control("file-201")->property("text").toString().isEmpty() && control("file-101")->property("text").toString().contains("Чтение и синхронизация позиции") && control("file-201")->property("text").toString().contains("без синхронизации") && control("file-205")->property("text").toString().contains("Только скачивание"),"format choices expose accessible labels and limitations before download");
    tap("file-201"); tap("formatCancel"); settle();
    require(client.detail()["fileId"].toInt() == 101, "cancel format selection preserves original file");
    tap("formatButton"); settle(); tap("file-201"); tap("formatConfirm"); settle();
    require(client.detail()["fileId"].toInt() == 201, "confirmed touch selection chooses PDF");
    require(wait(client, [&] { tap("downloadButton"); }), "touch downloads chosen PDF");
    const QString pdfPath = client.localFile(0);
    require(pdfPath.endsWith(".pdf"), "selected PDF stored with PDF extension");
    tap("formatButton"); settle(); tap("file-202"); tap("formatConfirm"); settle();
    require(wait(client, [&] { tap("downloadButton"); }), "touch downloads FB2 beside PDF");
    const QString fb2Path = client.localFile(0);
    require(fb2Path.endsWith(".fb2") && QFile::exists(pdfPath), "native multi-format files coexist");
    capture("downloaded-detail");
    tap("navigationButton"); settle();
    setFault("collections_without_media_type");
    require(wait(client, [&] { tap("collectionsTab"); }) && control("collectionList")->property("count").toInt() == 3,
            "touch displays collections without mediaType in the server response");
    capture("collections");
    setFault("features");
    require(wait(client, [&] { tap("collection-12"); }), "touch enters public collection"); capture("collection-books");
    require(item("searchField") != nullptr, "collection search field available");
    control("searchField")->setProperty("text", "Автор коллекции");
    require(wait(client, [&] { tap("searchButton"); }) && client.total() == 20, "search stays within collection");
    capture("collection-search");
    tap("downloadsTab"); settle(); capture("downloads");
    require(client.books().size() == 2, "UI groups two formats plus a separate downloaded book");
    require(!item("localSort") && !item("recentHeading") && !item("recentAction") && !item("syncStatusButton"),
            "Downloads has no sort selector, recent section or wide synchronization button");
    control("searchField")->setProperty("text","Очень ДЛИННОЕ"); tap("searchButton"); settle();
    require(client.localQuery()=="Очень ДЛИННОЕ" && control("catalog")->property("count").toInt()==1,"local Find submits Cyrillic query in real QML");
    capture("downloads-search"); tap("clearSearch"); settle();
    require(client.localQuery().isEmpty() && control("catalog")->property("count").toInt()==2,"local clear restores all books");
    tap("book-1"); settle(); capture("offline-details");
    for (int i=0; i<30 && (!readerBookIndexed(pdfPath) || !readerBookIndexed(fb2Path)); ++i) settle(200);
    require(readerBookIndexed(pdfPath) && readerBookIndexed(fb2Path), "native scanner indexes PDF and FB2");
    auto pickSyncFile = [&](int index) {
        const auto selector = item("syncFileSelector");
        require(selector && selector->isVisible() &&
                QMetaObject::invokeMethod(selector, "activated", Q_ARG(int, index)), "pick a file in the sync selector");
        settle();
    };
    auto syncOptions = [&] {
        const auto selector = item("syncFileSelector");
        require(selector && selector->isVisible(), "file selector displayed");
        QStringList options;
        for (int index = 0; index < selector->property("count").toInt(); ++index) {
            QString label;
            require(QMetaObject::invokeMethod(selector, "textAt", Q_RETURN_ARG(QString, label), Q_ARG(int, index)),
                    "read displayed file option");
            options.append(label);
        }
        return options;
    };
    tap("navigationButton"); settle();
    tap("syncButton"); settle();
    tap("syncBook-book:1"); settle();
    require(visible("syncDetails") && visible("syncState-202") && !visible("syncFileSelector") &&
            visible("retrySync-202") && control("retrySync-202")->property("text").toString()=="Синхронизировать позицию" &&
            !visible("syncState-201"),
            "one eligible FB2 opens directly even with a downloaded PDF beside it");
    tap("navigationButton"); settle();
    tap("navigationButton"); settle();
    require(wait(client,[&] { client.showDownloaded(false); }) && wait(client,[&] { client.showDetail(1); }),
            "load all variants before adding EPUB to downloaded library");
    client.selectFile(101);
    require(wait(client,[&] { client.downloadSelected(); }), "prepare EPUB beside PDF and FB2 for full-check UI");
    tap("navigationButton"); settle(); tap("navigationButton"); settle();
    reveal("settingsScroll","verifyLibraryButton");
    capture("library-check-settings");
    setFault("slow");
    require(!wait(client,[&] {
        tap("verifyLibraryButton");
        QTimer::singleShot(150,&client,[&] {
            require(client.verifyingLibrary() && visible("cancelVerificationButton"), "verification cancellation control appears");
            tap("cancelVerificationButton");
        });
    }) && !client.verifyingLibrary(), "UI cancellation stops full verification");
    setFault("changed");
    reveal("settingsScroll","verifyLibraryButton");
    require(!wait(client,[&] { tap("verifyLibraryButton"); }) && client.status().contains("отличается: 1"), "settings action checks files without synchronizing progress");
    tap("navigationButton"); settle();
    client.showDetail(1); settle(); client.selectFile(101); settle();
    require(client.detail()["remoteFileChanged"].toBool() && !visible("reconcilePositions") &&
            control("fileCheckResult")->property("text").toString().contains("приостановлен"), "card exposes durable mismatch warning");
    require(control("downloadButton")->property("text").toString()=="Читать локально", "valid local file remains readable when the server file differs");
    reveal("detailScroll","redownloadButton"); capture("library-check-mismatch");
    setFault("features");
    require(wait(client,[&] { tap("redownloadButton"); }) && !client.detail()["remoteFileChanged"].toBool(), "card redownload action clears verified mismatch");
    const auto epubPath = destination+"/"+ClientWorkerCheck::record(client, "101").value("filename").toString();
    client.closeDetail(); client.showDownloaded(true); settle();
    tap("syncButton"); settle();
    require(visible("syncList") && control("syncList")->property("count").toInt()==1 && client.syncSummary()["total"].toInt()==1,
            "sync list groups the downloaded EPUB and FB2 into one book and excludes PDF");
    capture("sync-list");
    require(QMetaObject::invokeMethod(item("syncFilter"),"activated",Q_ARG(int,3)),"select synced in native combo"); settle();
    require(control("syncList")->property("count").toInt()==0, "unverified book does not appear under synchronized filter");
    require(QMetaObject::invokeMethod(item("syncFilter"),"activated",Q_ARG(int,1)),"select waiting in native combo"); settle();
    require(control("syncList")->property("count").toInt()==1, "waiting filter exposes the unverified book");
    require(QMetaObject::invokeMethod(item("syncFilter"),"activated",Q_ARG(int,0)),"select all in native combo"); settle(); tap("syncBook-book:1"); settle();
    require(visible("syncDetails") && visible("syncFileSelector") && syncOptions().size()==2 &&
            syncOptions().filter("EPUB").size()==1 && syncOptions().filter("FB2").size()==1 &&
            !syncOptions().join(" ").contains(".epub") && !syncOptions().join(" ").contains(".fb2"),
            "different formats show compact choices with no duplicate filename information");
    const auto epubOption = QString("syncFileOption-%1").arg(syncOptions().indexOf(syncOptions().filter("EPUB").first())).toLatin1();
    const auto selectionBeforePopup = window->property("selectedSyncFileId").toInt();
    tap("syncFileSelector"); settle();
    capture("sync-formats-open");
    pressKey(Qt::Key_Escape);
    require(visible("syncDetails") && !visible(epubOption.constData()) && selectionBeforePopup > 0 && window->property("selectedSyncFileId").toInt() == selectionBeforePopup,
            "hardware Back closes the selector without changing the selected file");
    tap("syncFileSelector"); settle();
    tap(epubOption.constData()); settle();
    require(visible("syncState-101") && !visible("syncState-202"), "only the selected EPUB exposes sync status");
    capture("sync-details");
    reveal("syncDetails", "syncAbout-101");
    tap("syncAbout-101"); settle();
    require(client.detailVisible() && client.detail()["fileId"].toInt()==101, "About opens the selected EPUB");
    tap("navigationButton"); settle();
    require(visible("syncDetails") && visible("syncState-101"), "returning from About keeps the selected EPUB");
    auto progressRequests = [&] {
        QFile counts(QFileInfo(fault).dir().filePath("requests.json"));
        require(counts.open(QIODevice::ReadOnly), "read isolated fixture request counts");
        const auto requests = QJsonDocument::fromJson(counts.readAll());
        require(requests.isObject(), "fixture request counts are valid");
        const auto object = requests.object();
        return qMakePair(object.value("GET /api/v1/reading-progress?fileId=101").toInt(),
                         object.value("PUT /api/v1/reading-progress").toInt());
    };
    {
        QString position;
        require(QFileInfo(epubPath).canonicalPath() == destination && !QFileInfo(epubPath).isSymLink() &&
                waitUntil([&] { return readerBookIndexed(epubPath) && readerPosition(epubPath, &position); }) &&
                readerFileState(epubPath) == ReaderFileState::Closed, "the isolated EPUB is registered and closed");
        if (!epubPosition(epubPath, nativeCfi(position), nullptr)) {
            // Replace the scanner placeholder only on the synthetic copy, through the guarded firmware API.
            const auto prepared = prepareReaderPosition(epubPath, "epubcfi(/6/2!/4/14/1)");
            require(saveReaderPosition(epubPath, position, prepared, readerProfile()).isEmpty() &&
                    readerPosition(epubPath, &position) && nativeCfi(position) == prepared.cfi,
                    "prepare an exact position for the closed fixture book");
        }
        const auto local = nativeCfi(position);
        const bool at42 = sameEpubPosition(epubPath, local, "epubcfi(/6/2!/4/42/1)");
        const QString remote = at42 ? "epubcfi(/6/2!/4/62/1)" : "epubcfi(/6/2!/4/42/1)";
        auto original = ClientWorkerCheck::record(client, "101");
        original.remove("progress");
        original.remove("syncStatus");
        const auto prepareRetry = [&] {
            require(ClientWorkerCheck::save(client, "101", original), "prepare an unchecked EPUB for the same sync action");
            ClientWorkerCheck::publish(client);
            settle();
            reveal("syncDetails", "retrySync-101");
        };
        const auto before = progressRequests();
        prepareRetry();
        setFault(at42 ? "progress_at_62" : "progress_at_42");
        require(!wait(client, [&] { tap("retrySync-101"); }) && client.progressConflict() &&
                visible("conflictLocal") && visible("conflictRemote"), "the active sync card still presents a real conflict");
        tap("deferConflict"); settle();
        prepareRetry();
        bool modal = false, completed = false;
        QObject observer;
        QObject::connect(&client, &Client::conflictChanged, &observer, [&] {
            modal = modal || client.progressConflict() || !client.conflictPositions().isEmpty();
        });
        setFault("hold_progress");
        tap("retrySync-101");
        require(waitUntil([&] {
            QFile marker(fault.fileName());
            return marker.open(QIODevice::ReadOnly) && marker.readAll() == "progress_waiting";
        }), "hold the second progress GET while the sync card is open");
        pressKey(Qt::Key_Escape);
        require(client.busy() && visible("syncList") && !visible("syncDetails") && window->property("uiContext") == "sync",
                "hardware Back closes just the sync card while its response is pending");
        const bool success = waitForClient(client, [&] { setFault("features"); }, &completed);
        settle();
        const auto saved = readObject(ClientWorkerCheck::scope(client) + "/records/101.json")["progress"].toObject();
        const auto after = progressRequests();
        QString afterPosition;
        require(completed && !success && !modal && !client.progressConflict() && visible("syncList") &&
                !visible("deferConflict") && saved["conflictLocal"] == local && saved["conflictRemote"].toObject()["cfi"] == remote &&
                after.first == before.first + 2 && after.second == before.second &&
                readerPosition(epubPath, &afterPosition) && afterPosition == position,
                "the late reply keeps both coordinates on disk without reopening a dialog, uploading or moving the reader");
    }
    tap("navigationButton"); settle();
    require(wait(client,[&] { client.showDownloaded(false); }) && wait(client,[&] { client.showDetail(1); }),
            "load details for a second EPUB");
    client.selectFile(203);
    require(wait(client,[&] { client.downloadSelected(); }), "download a second EPUB without replacing the first EPUB or FB2");
    client.closeDetail(); client.showDownloaded(true); settle();
    // Set up contrasting states in the isolated account journal.
    const auto key=QCryptographicHash::hash((client.server()+"\n"+client.username()).toUtf8(),QCryptographicHash::Sha256).toHex().left(24);
    QFile duplicateRecord(root+"/"+QString::fromLatin1(key)+"/records/203.json");
    require(duplicateRecord.open(QIODevice::ReadOnly), "read second EPUB download record");
    auto duplicate = QJsonDocument::fromJson(duplicateRecord.readAll()).object(); duplicateRecord.close();
    duplicate.remove("syncStatus");
    duplicate.remove("progress");
    require(duplicateRecord.open(QIODevice::WriteOnly|QIODevice::Truncate) &&
            duplicateRecord.write(QJsonDocument(duplicate).toJson())>0, "seed unverified second EPUB"); duplicateRecord.close();
    QFile recordFile(root+"/"+QString::fromLatin1(key)+"/records/101.json");
    require(recordFile.open(QIODevice::ReadOnly), "read isolated download record");
    auto record=QJsonDocument::fromJson(recordFile.readAll()).object(); recordFile.close();
    record["progress"]=QJsonObject{{"profile",readerProfile()},{"conflictLocal","epubcfi(/6/2!/4/14/1:0)"},
        {"conflictRemote",QJsonObject{{"cfi","epubcfi(/6/2!/4/42/1:0)"},{"percentage",40},{"pageNumber",QJsonValue::Null}}}};
    require(recordFile.open(QIODevice::WriteOnly|QIODevice::Truncate) && recordFile.write(QJsonDocument(record).toJson())>0, "seed isolated conflict"); recordFile.close();
    tap("syncButton"); settle();
    require((client.configure(client.server(),client.username()) && waitForLibrary(client)), "reload saved conflict without network authentication"); settle();
    require(visible("syncList"), "reloading the account restores the sync list");
    tap("syncBook-book:1"); settle();
    const auto duplicateOptions = syncOptions();
    const auto epubs = duplicateOptions.filter("EPUB");
    require(duplicateOptions.size()==3 && epubs.size()==2 && epubs[0]!=epubs[1] &&
            epubs.filter("Первое издание.epub").size()==1 && epubs.filter("Другое издание.epub").size()==1 &&
            epubs.filter("КБ").size()==2 && epubs.filter("Ещё не проверено").size()==1 &&
            visible("choosePosition-101") && !visible("retrySync-101") && !visible("syncState-203"),
            "duplicate EPUB choices show names, sizes and different statuses while the card shows one action group");
    const auto secondEpub = duplicateOptions.indexOf(epubs.filter("Другое издание.epub").first());
    const auto firstEpub = duplicateOptions.indexOf(epubs.filter("Первое издание.epub").first());
    const auto selectedLabel = control("syncFileSelector")->property("displayText").toString();
    require(selectedLabel.contains("Первое издание.epub") && selectedLabel.contains("КБ") &&
            !selectedLabel.contains(control("syncState-101")->property("text").toString()),
            "the closed selector identifies the edition without repeating the card status");
    tap("syncFileSelector"); settle(); capture("sync-editions-open");
    const auto alternateOption = QString("syncFileOption-%1").arg(secondEpub).toLatin1();
    tap(alternateOption.constData()); settle();
    require(visible("retrySync-203") && visible("syncReadLocal-203") && !visible("choosePosition-101"),
            "choosing the second EPUB switches all actions to that edition");
    capture("sync-edition-selected");
    reveal("syncDetails", "syncAbout-203"); tap("syncAbout-203"); settle();
    require(client.detailVisible() && client.detail()["fileId"].toInt()==203, "About uses the chosen duplicate EPUB file ID");
    tap("navigationButton"); settle();
    require(visible("syncDetails") && visible("syncState-203"), "return from About keeps the chosen duplicate EPUB");
    pickSyncFile(firstEpub);
    tap("choosePosition-101"); settle();
    require(!visible("conflictLoginButton") && !visible("loginButton"),
            "saved session does not offer redundant login in conflict or screen header");
    require(client.progressConflict() && !control("applyConflict")->isEnabled() && !control("conflictLocal")->property("checked").toBool() && !control("conflictRemote")->property("checked").toBool(), "offline conflict preview has no default choice and cannot write");
    capture("sync-conflict-offline");
    tap("conflictLocal"); settle();
    require(!control("applyConflict")->isEnabled(), "choosing a valid position offline does not enable apply");
    tap("deferConflict"); settle();
    require(!client.progressConflict() && client.syncBooks()[0].toMap()["state"]=="conflict", "later closes the dialog but retains the conflict");
    require(wait(client,[&] { client.restoreSession(); }), "restore test session for conflict controls");
    require(recordFile.open(QIODevice::ReadOnly), "read conflict journal before Later");
    const auto conflictJournal = recordFile.readAll(); recordFile.close();
    const auto requestsBeforeDeferring = progressRequests();
    QString positionBeforeDeferring;
    require(waitUntil([&] { return readerPosition(epubPath, &positionBeforeDeferring); }), "native EPUB position available");
    tap("choosePosition-101"); settle();
    require(!control("applyConflict")->isEnabled(), "reopening conflict clears the old radio selection");
    tap("conflictRemote"); settle();
    require(control("applyConflict")->isEnabled(), "authenticated explicit selection enables apply");
    for (int opening=0; opening<3; ++opening) {
        capture("sync-conflict-selected");
        const QImage frame(root+"/sync-conflict-selected.png");
        for (const auto name : {"applyConflictLabel","deferConflictLabel"}) {
            const auto label=item(name);
            require(label && label->isVisible() && !label->property("text").toString().isEmpty(), "conflict footer label exists");
            const auto bounds=label->mapRectToScene(label->boundingRect()).toAlignedRect().intersected(frame.rect());
            int ink=0;
            for (int y=bounds.top(); y<=bounds.bottom(); ++y)
                for (int x=bounds.left(); x<=bounds.right(); ++x) {
                    const int gray=qGray(frame.pixel(x,y));
                    if (QString::fromLatin1(name)=="applyConflictLabel" ? gray>220 : gray<40) ++ink;
                }
            require(ink>100, "conflict footer text is rendered in captured pixels");
        }
        tap("deferConflict"); settle();
        if (opening<2) {
            tap("choosePosition-101"); settle();
            require(!control("applyConflict")->isEnabled(), "repeated opening clears selection");
            tap("conflictRemote"); settle();
        }
    }
    QString positionAfterDeferring;
    require(recordFile.open(QIODevice::ReadOnly), "read conflict journal after Later");
    require(recordFile.readAll()==conflictJournal && progressRequests()==requestsBeforeDeferring &&
            readerPosition(epubPath, &positionAfterDeferring) &&
            positionAfterDeferring==positionBeforeDeferring,
            "Later keeps the journal and native position unchanged and sends no progress request");
    recordFile.close();
    pickSyncFile(secondEpub);
    bool retryCompleted = false;
    reveal("syncDetails", "retrySync-203");
    waitForClient(client, [&] { tap("retrySync-203"); }, &retryCompleted);
    settle();
    require(retryCompleted && client.feedback()["fileId"].toInt()==203 && !client.detailVisible() &&
            visible("syncDetails") && visible("syncState-203") &&
            !visible("syncState-101") && control("syncState-203")->property("text").toString()!="Ещё не проверено",
            "sync targets the second EPUB and the refreshed card keeps that file selected");
    if (client.progressConflict()) {
        tap("deferConflict"); settle();
    }
    tap("navigationButton"); settle();
    require(visible("syncList") && !visible("syncDetails"), "back from a reading position returns to the sync list");
    capture("sync-list-conflict");
    tap("navigationButton"); settle();
    require(visible("catalog") && !visible("syncList"), "back restores the downloaded library");
    require(client.syncModel()->rowCount() == client.syncBooks().size() && !client.syncSummary().contains("books"),
            "QML sync list and counters share the same snapshot");
    setFault("always401");
    require(!wait(client,[&] { client.showDownloaded(false); }) && !client.hasSavedSession(), "UI final 401 invalidates saved connection");
    require(visible("loginButton") && control("loginButton")->parentItem() == item("header") && !control("syncButton")->isEnabled(), "expired authorization shows header login and disables sync");
    capture("expired-session");
    tap("loginButton"); settle();
    require(visible("passwordField"), "catalog header sign-in opens the form directly after final 401");
    tap("navigationButton"); settle();
    require(!client.offlineOnly() && visible("catalog") && !visible("passwordField"), "back from sign-in restores the catalog");
    client.showSyncFile(101); settle();
    tap("loginButton"); settle();
    require(visible("passwordField"), "book details header sign-in opens the form directly after final 401");
    pressKey(Qt::Key_Escape);
    require(client.detailVisible() && !visible("passwordField"), "back from sign-in restores book details");
    client.inspectConflict(101);
    require(waitUntil([&] { return client.progressConflict() && !client.busy(); }), "signed-out position dialog is ready");
    tap("conflictLoginButton"); settle();
    require(visible("passwordField"), "sign-in from the position dialog opens the form directly");
    pressKey(Qt::Key_Escape);
    const auto conflictLogin = item("conflictLoginButton");
    require(client.progressConflict() && conflictLogin && conflictLogin->isVisible(), "back from sign-in restores the position dialog");
    pressKey(Qt::Key_Escape);
    require(!client.progressConflict() && visible("detailScroll"), "hardware Back closes the restored conflict on its book");
    tap("loginButton"); settle();
    require(visible("passwordField"), "open password form for reauthentication");
    control("passwordField")->setProperty("text","demo"); setFault("features");
    int configured = 0;
    const auto settingsConnection = QObject::connect(&client,&Client::completed,&client,[&](const QString &operation,bool) {
        if (operation=="settings") ++configured;
    });
    require(wait(client,[&] { tap("loginButton"); }) && configured==1 && client.authenticated(),
            "QML login configures account once and restores catalog access");
    QObject::disconnect(settingsConnection);
    require(!visible("loginButton") && visible("syncButton") && control("syncButton")->isEnabled(), "successful login returns to catalog and re-enables sync");
    auto edge=[&](const char *view,int direction) {
        auto v=item(view); v->setProperty("contentY",direction>0 ? qMax(0.0,v->property("contentHeight").toDouble()-v->height()) : 0.0); settle();
    };
    const auto oldBooks=client.books(); const int oldPage=client.page();
    edge("catalog",1); const double oldOffset=control("catalog")->property("contentY").toDouble();
    setFault("error");
    require(!wait(client,[&] { tap("nextPage"); }) && client.page()==oldPage && client.books()==oldBooks &&
        qAbs(control("catalog")->property("contentY").toDouble()-oldOffset)<1,"failed next portion preserves actual QML books and scroll offset");
    capture("catalog-page-error"); setFault("features");
    require(wait(client,[&] { tap("retryOperation"); }) && client.page()==oldPage+1 && control("catalog")->property("contentY").toDouble()==0,
        "context retry loads the exact failed next portion at its beginning");
    edge("catalog",1); require(wait(client,[&] { tap("nextPage"); }) && client.page()==2 && client.books().size()==3,
        "list reaches the final three of 23 books");
    require(control("catalogRange")->property("text").toString()=="Книги 21–23 из 23","range reports book numbers instead of ambiguous pages");
    edge("catalog",-1); require(wait(client,[&] { tap("previousPage"); }) && client.page()==1,"list returns to middle portion");
    edge("catalog",-1); require(wait(client,[&] { tap("previousPage"); }) && client.page()==0,"list returns to first portion");
    edge("catalog",-1); tap("coverViewButton"); settle();
    edge("coverCatalog",1); require(wait(client,[&] { tap("nextPage"); }) && client.page()==1,"grid middle portion");
    edge("coverCatalog",1); require(wait(client,[&] { tap("nextPage"); }) && client.page()==2 && client.books().size()==3,"grid final portion");
    edge("coverCatalog",-1); require(wait(client,[&] { tap("previousPage"); }) && client.page()==1,"grid back middle");
    edge("coverCatalog",-1); require(wait(client,[&] { tap("previousPage"); }) && client.page()==0,"grid back first");
    tap("listViewButton"); settle(); control("catalog")->setProperty("contentY",0); settle();
    setFault("long_ui"); require(wait(client,[&] { client.showDetail(1); }),"load unusually long metadata in real QML");
    capture("long-metadata");
    require(!control("detailTitle")->property("truncated").toBool() &&
        !control("detailEdition")->property("truncated").toBool() && control("detailEdition")->property("text").toString().contains("Жанр 49") &&
        control("detailEdition")->mapToScene(QPointF(0,control("detailEdition")->height())).y() <= control("detailReading")->mapToScene(QPointF()).y(),"long edition metadata wraps completely without overlapping reading actions");
    reveal("detailScroll", "formatButton");
    tap("formatButton"); settle();
    auto detailY = [&] { return control("detailScroll")->property("contentItem").value<QQuickItem *>()->property("contentY").toDouble(); };
    const double blockedY = detailY();
    pressKey(Qt::Key_PageDown);
    require(visible("formatConfirm") && detailY() == blockedY,"format dialog has priority over page navigation");
    const auto downloadOnlyFormat = item("file-205");
    require(downloadOnlyFormat, "download-only format has a delegate");
    auto formatsView = downloadOnlyFormat->parentItem();
    while (formatsView && !formatsView->property("contentY").isValid()) formatsView = formatsView->parentItem();
    require(formatsView && QMetaObject::invokeMethod(formatsView, "positionViewAtEnd"), "scroll to the last format option");
    settle();
    tap("file-205");
    require(window->property("pendingFileId").toInt()==205, "touch selects the download-only format");
    tap("formatConfirm"); setFault("features");
    require(client.detail()["fileId"].toInt()==205, "format confirmation selects the download-only file");
    reveal("detailScroll", "downloadButton");
    require(wait(client,[&] { tap("downloadButton"); }) && !visible("downloadButton"),"download-only format never offers an active reading button");
    capture("download-only"); client.closeDetail(); client.showDownloaded(true); settle();
    tap("syncButton"); settle();
    QMetaObject::invokeMethod(item("syncFilter"),"activated",Q_ARG(int,1)); settle(); setFault("slow_progress");
    require(control("syncList")->property("count").toInt()==0 && control("syncAllStatusButton")->isEnabled() &&
            control("syncAllStatusButton")->property("text").toString()=="Синхронизировать все книги",
            "batch action advertises all books and remains available when the current filter shows none");
    require(!wait(client,[&] {
        tap("syncAllStatusButton");
        QTimer::singleShot(100,&client,[&] {
            require(client.syncBatch()["running"].toBool() && client.syncBatch()["total"].toInt()==3 &&
                    visible("stopSync"), "batch queues all three eligible files from the filtered-out book");
            require(window->grabWindow().save(root+"/sync-running.png"),"capture running batch");
            tap("stopSync"); require(!control("stopSync")->isEnabled(),"repeated stop is disabled");
        });
    }) && !client.busy() && window->property("syncFilter")=="waiting","stop returns control to local reading and preserves the selected filter");
    capture("sync-stopped"); tap("navigationButton"); settle();
    require(QMetaObject::invokeMethod(window,"editConnection"),"open settings for connection message isolation"); settle();
    tap("addConnection"); settle();
    require(control("operationMessage")->property("text").toString().isEmpty(),"sync result never appears on the connection form");
    tap("navigationButton"); tap("navigationButton"); settle();
    // Only the isolated client journal is seeded for pending and conflict UI states.
    require(recordFile.open(QIODevice::ReadOnly),"read isolated state for pending card");
    record=QJsonDocument::fromJson(recordFile.readAll()).object(); recordFile.close();
    record["progress"]=QJsonObject{{"profile",readerProfile()},{"pending",QJsonObject{{"cfi","epubcfi(/6/2!/4/42/1:0)"},{"percentage",40}}}};
    require(recordFile.open(QIODevice::WriteOnly|QIODevice::Truncate) && recordFile.write(QJsonDocument(record).toJson())>0,"seed pending client journal"); recordFile.close();
    require((client.configure(client.server(),client.username()) && waitForLibrary(client)),"reload pending state"); client.showSyncFile(101); settle();
    require(!visible("loginButton") && !control("syncButton")->isEnabled(), "saved session in book details hides login while sync waits for authorization");
    capture("signed-out-details");
    require(control("downloadButton")->property("text").toString()=="Читать с позиции ридера" && visible("reconcilePositions") &&
            control("reconcilePositions")->property("text").toString()=="Синхронизировать позицию",
            "pending card exposes local reading and a separate single-file sync action");
    capture("card-pending");
    record["progress"]=QJsonObject{{"profile",readerProfile()},{"conflictLocal","epubcfi(/6/2!/4/14/1:0)"},
        {"conflictRemote",QJsonObject{{"cfi","epubcfi(/6/2!/4/42/1:0)"},{"percentage",40}}}};
    require(recordFile.open(QIODevice::WriteOnly|QIODevice::Truncate) && recordFile.write(QJsonDocument(record).toJson())>0,"seed conflict card journal"); recordFile.close();
    require((client.configure(client.server(),client.username()) && waitForLibrary(client)),"reload card conflict"); client.showSyncFile(101); settle();
    require(control("downloadButton")->property("text").toString()=="Выбрать позицию" && visible("readReaderPosition"),"conflict primary action and secondary local reading stay distinct");
    capture("card-conflict");
    reveal("detailScroll", "downloadButton");
    tap("downloadButton"); settle(); require(client.progressConflict(),"primary conflict action opens the checked position dialog"); tap("deferConflict");

    // Verify the populated screens after switching the same production QML to English.
    app.removeTranslator(&russian);
    QLocale::setDefault(QLocale("en"));
    client.retranslate(); engine.retranslate();
    client.closeDetail(); client.showDownloaded(true); settle();
    require(control("bookAction-2")->property("text").toString() == "Read" &&
            control("reading-2")->property("text").toString() == "In BookOrbit: read", "English reading action and completed status keep their labels");
    client.showSyncFile(101); settle();
    require(control("downloadButton")->property("text").toString()=="Choose position" && visible("reconcilePositions") &&
            control("reconcilePositions")->property("text").toString()=="Sync reading position",
            "English book actions after live retranslation");
    capture("card-conflict-en");
    reveal("detailScroll", "downloadButton");
    tap("downloadButton"); settle();
    require(client.progressConflict(), "English position dialog opens");
    capture("position-dialog-en"); tap("deferConflict");
    client.closeDetail(); settle();
    require(client.authenticated() || wait(client, [&] { client.restoreSession(); }), "restore the saved account before opening Sync from the header");
    tap("syncButton"); settle();
    require(control("syncFilter")->property("currentIndex").toInt()==QStringList{"all","waiting","attention","synced"}.indexOf(client.syncFilter()),
        "translated selector displays the actual retained sync filter");
    client.setSyncFilter("all"); settle();
    require(control("syncFilter")->property("currentIndex").toInt()==0 && control("syncList")->property("count").toInt()==client.syncSummary()["total"].toInt(),
        "all-groups selector and visible model agree after retranslation");
    require(client.syncBookDetails("book:1").value("label").toString()=="Positions differ","sync model retranslates its cached status labels");
    require(control("syncAllStatusButton")->property("text").toString()=="Sync all books", "batch scope is explicit in English");
    tap("syncBook-book:1"); settle();
    require(visible("choosePosition-101") && control("choosePosition-101")->property("text").toString()=="Choose position" &&
            syncOptions().filter("EPUB · Positions differ").size()==1 && syncOptions().filter("KiB").size()==2,
            "English file choices and the selected conflict action retranslate");
    capture("sync-en");
    const auto englishOptions = syncOptions();
    pickSyncFile(englishOptions.indexOf(englishOptions.filter("FB2").first()));
    require(visible("retrySync-202") && control("retrySync-202")->property("text").toString()=="Sync reading position",
            "English sync card names the single-file action");

    std::printf("PDF=%s\nFB2=%s\n", qPrintable(pdfPath), qPrintable(fb2Path));
    require(warnings == 0, "no QML warnings during navigation and downloads");
    if (argc > 3) { QTimer::singleShot(180000, &app, &QCoreApplication::quit); return app.exec(); }
    // The stock reader takes focus, so leave this check until the end.
    pickSyncFile(englishOptions.indexOf(englishOptions.filter("Другое издание.epub").first()));
    reveal("syncDetails", "syncAbout-203");
    tap("syncAbout-203"); settle();
    setFault("book_file_policy_empty");
    require(wait(client,[&] { client.refreshDetail(); }), "load a book whose server editions have disappeared");
    reveal("detailScroll", "readLocalEdition-201");
    require(visible("readLocalEdition-201") && control("readLocalEdition-201")->isEnabled() &&
            control("readLocalEdition-201")->property("text").toString().contains("PDF #201") &&
            visible("readLocalEdition-203") && control("readLocalEdition-203")->isEnabled() &&
            control("readLocalEdition-203")->property("text").toString().contains("EPUB #203") &&
            !control("downloadButton")->isEnabled(),
            "PB634 card offers separate local PDF and EPUB actions when the server has no editions");
    bool opened = false;
    QObject::connect(&client, &Client::completed, &app, [&](const QString &operation, bool success) {
        if (operation=="open") opened = success;
    });
    const int clientTask = GetCurrentTask();
    require(wait(client,[&] { tap("readLocalEdition-201"); }) && opened && client.feedback()["fileId"].toInt()==201 &&
            waitUntil([&] { return readerFileState(pdfPath)==ReaderFileState::Open; }),
            "PB634 local edition action opens file 201 at its registered PDF path");
    SetActiveTask(clientTask, 0);
    require(waitUntil([&] { int task=-1, subtask=-1; GetActiveTask(&task,&subtask); return task == clientTask; }),
            "restore the PB634 client foreground before the Sync reading action");
    setFault("features");
    settle();
    tap("navigationButton"); settle();
    reveal("syncDetails", "syncReadLocal-203");
    opened = false;
    require(wait(client,[&] { tap("syncReadLocal-203"); }) && opened && client.feedback()["fileId"].toInt()==203,
            "Read locally dispatches the selected EPUB to the stock reader");
    require(warnings == 0, "native local edition actions complete without QML warnings");
}
