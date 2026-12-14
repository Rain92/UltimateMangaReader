// The contract of the download jobs, against tests/harness/testserver.py.
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>

#include "device.h"
#include "downloadqueue.h"
#include "harness.h"
#include "networkmanager.h"
#include "staticsettings.h"
#include "task.h"
#include "utils.h"

// coroutines for the tests of Task

static Task<Result<QString>> fetchText(NetworkManager *nm, QString url)
{
    DownloadRequest request;
    request.url = url;
    request.timeout = 3000;
    auto job = nm->download(request);
    if (!co_await job)
        co_return Err(job->error);
    co_return job->text();
}

// two downloads at the same time, the second one is awaited after the first
static Task<qsizetype> fetchTwo(NetworkManager *nm, QString url1, QString url2)
{
    auto a = fetchText(nm, url1);
    auto b = fetchText(nm, url2);
    auto textA = co_await a;
    auto textB = co_await b;
    co_return (textA ? textA->size() : -100) + (textB ? textB->size() : -100);
}

static Task<> countLater(int *counter, int ms)
{
    co_await delay(ms);
    (*counter)++;
}

static Task<bool> waitAtMost(NetworkManager *nm, QString url, int maxWait)
{
    DownloadRequest request;
    request.url = url;
    auto job = nm->download(request);
    bool completed = co_await waitFor(job, maxWait);
    co_return completed || job->isFinished();
}

static Task<bool> firstOfTwo(NetworkManager *nm, QString slowUrl, QString fastUrl)
{
    DownloadRequest slow, fast;
    slow.url = slowUrl;
    fast.url = fastUrl;
    auto slowJob = nm->download(slow);
    auto fastJob = nm->download(fast);
    co_await anyFinished({slowJob.get(), fastJob.get()}, 0);
    co_return fastJob->isCompleted && !slowJob->isFinished();
}

static Task<bool> awaitQueue(NetworkManager *nm, QStringList urls)
{
    DownloadQueue queue(nm, urls, 2, nullptr, false);
    queue.start();
    co_return co_await queue;
}

int jobTests(NetworkManager &nm, const QString &base)
{
    int failures = 0;
    auto check = [&](const char *what, bool ok)
    {
        out << (ok ? "PASS " : "FAIL ") << what << "\n";
        // kept if run.sh's time limit kills the harness
        out.flush();
        failures += !ok;
    };
    auto request = [&](const QString &path, int timeout = 3000)
    {
        DownloadRequest request;
        request.url = base + path;
        request.timeout = timeout;
        return request;
    };

    {
        auto job = nm.download(request("/delay/3", 500));
        QElapsedTimer t;
        t.start();
        bool ok = job->await();
        check("the timeout ends the download", !ok && t.elapsed() < 1500);
        check("timeout error", job->error.code == Error::Timeout && job->error.message == "Download timeout.");
        check("timed out job is finished and aborted", job->hasFailed() && DownloadJobBase::activeReplies() == 0);
    }
    {
        auto job = nm.download(request("/delay/1", 3000));
        bool ok = job->await(200);
        check("await with a limit doesn't stop the download", !ok && !job->isFinished());
        check("the download goes on", job->await() && job->text() == "late");
    }
    {
        auto job = nm.download(request("/status/404"));
        bool ok = job->await();
        check("404 fails without retry", !ok && job->httpStatus == 404 && job->error.code == Error::Http &&
                                             job->error.httpStatus == 404 && job->error.message.contains("404"));
        check("the body of an error response is kept", job->text() == "status");
    }
    {
        auto job = nm.download(request("/flaky/1"));
        bool ok = job->await();
        check("503 is retried", ok && job->text() == "ok after retry");
    }
    {
        auto plain = nm.download(request("/flaky400/1"));
        auto r = request("/flaky400/2");
        r.retryStatuses = {400};
        auto retried = nm.download(r);
        check("400 isn't retried by default", !plain->await() && plain->httpStatus == 400);
        check("statuses of the request are retried", retried->await() && retried->text() == "ok after 400");
    }
    {
        auto job = nm.download(request("/retryafter/1/a", 4000));
        QElapsedTimer t;
        t.start();
        bool ok = job->await();
        check("Retry-After is waited for", ok && t.elapsed() >= 950 && job->text() == "ok after retry-after");

        auto late = nm.download(request("/retryafter/2/b", 1000));
        t.restart();
        check("a Retry-After past the timeout fails right away",
              !late->await() && late->httpStatus == 429 && t.elapsed() < 500);
    }
    {
        auto r = request("/status/503", 1200);
        auto job = nm.download(r);
        QElapsedTimer t;
        t.start();
        bool ok = job->await();
        check("retries end in time", !ok && job->httpStatus == 503 && t.elapsed() >= 450 && t.elapsed() < 1300);
        check("no activity left after the retries", DownloadJobBase::activeReplies() == 0);
    }
    {
        auto job = nm.download(request("/redirect"));
        bool ok = job->await();
        check("redirect followed, final url", ok && job->text() == "final" && job->url.endsWith("/final") &&
                                                  job->request.url.endsWith("/redirect"));
    }
    {
        auto r = request("/headers");
        r.headers = {{"Referer", "https://example.org/"}};
        auto job = nm.download(r);
        bool ok = job->await();
        check("request headers sent", ok && job->text().contains("Referer: https://example.org/") &&
                                          job->text().contains("Chrome/"));
    }
    {
        auto job = nm.download(request("/image/10x10"));
        bool ok = job->await();
        check("response headers, content type", ok && job->contentType() == "image/png" &&
                                                    job->responseHeader("content-type") == "image/png" &&
                                                    !job->responseHeaders.isEmpty());

        auto r = request("/file/head");
        r.headOnly = true;
        auto head = nm.download(r);
        check("HEAD: the headers only", head->await() && head->httpStatus == 200 && head->buffer.isEmpty() &&
                                            head->responseHeader("Content-Length") == "10000");
    }
    {
        auto job = nm.download(request("/delay/2"));
        QTimer::singleShot(100, job.get(), [job]() { job->cancel(); });
        QElapsedTimer t;
        t.start();
        bool ok = job->await();
        check("cancel ends the download", !ok && t.elapsed() < 1000 && job->error.isCancelled());
        QCoreApplication::processEvents();
        check("a cancelled download leaves no activity", DownloadJobBase::activeReplies() == 0);
    }
    {
        // the signals come from the event loop, also for a job that fails right away
        bool signalled = false;
        auto job = nm.downloadAsFile(base + "/file/a", "/proc/nonexistent/dir/a.jpg");
        QObject::connect(job.get(), &DownloadJobBase::downloadError, [&]() { signalled = true; });
        QElapsedTimer t;
        t.start();
        while (!signalled && t.elapsed() < 2000)
            QCoreApplication::processEvents();
        check("unwritable file fails from the event loop",
              signalled && job->error.code == Error::Storage && job->error.message.startsWith("Can't create file"));
    }
    {
        QString dir = CONF.cacheDir + "jobtest/";
        QDir(dir).removeRecursively();
        auto a = nm.downloadAsFile(base + "/file/same", dir + "a.bin");
        auto b = nm.downloadAsFile(base + "/file/same", dir + "b.bin");
        auto a2 = nm.downloadAsFile(base + "/file/same", dir + "a.bin");
        bool ok = a->await(3000) && b->await(3000);
        check("same url, two files: both written", ok && a != b && a == a2 && QFileInfo(dir + "a.bin").size() == 10000 &&
                                                      QFileInfo(dir + "b.bin").size() == 10000 &&
                                                      !QFile::exists(dir + "a.bin.part"));
        auto c = nm.downloadAsFile(base + "/file/same", dir + "a.bin");
        check("a finished job that is still held is handed out", c == a && c->isCompleted);
        a.clear();
        a2.clear();
        c.clear();
        b.clear();
        QCoreApplication::processEvents();

        bool again = false;
        auto d = nm.downloadAsFile(base + "/file/same", dir + "a.bin");
        QObject::connect(d.get(), &DownloadJobBase::completed, [&]() { again = true; });
        awaitSignal(d.get(), 2000, &DownloadJobBase::completed);
        check("new job for an existing file completes (signalled)", d->isCompleted && again);
    }
    {
        QString dir = CONF.cacheDir + "jobtest/";
        auto file = nm.downloadAsFile(base + "/delay/1", dir + "cancelled.bin");
        bool started = QFile::exists(dir + "cancelled.bin.part");
        file->cancel();
        check("a cancelled file download removes its part",
              started && !QFile::exists(dir + "cancelled.bin.part"));

        // the page is there quickly, its appendix isn't
        ImageLink link = ImageLink::fromUrl(base + "/image/10x10");
        link.appendUrl = base + "/delay/1";
        auto page = nm.downloadAsScaledImage(link, dir + "appendix.jpg");
        DownloadJobBase::waitMs(300);
        page->cancel();
        QCoreApplication::processEvents();
        int afterCancel = DownloadJobBase::activeReplies();
        DownloadJobBase::waitMs(1200);
        check("a cancelled page stops loading its appendix, it isn't saved",
              page->error.isCancelled() && afterCancel == 0 && !QFile::exists(dir + "appendix.jpg"));

        bool linkFailed = false;
        auto c = QObject::connect(&nm, &NetworkManager::imageDownloadFailed, [&]() { linkFailed = true; });
        auto unsaved = nm.downloadAsScaledImage(ImageLink::fromUrl(base + "/image/10x10"),
                                                "/proc/nonexistent/dir/page.jpg");
        unsaved->await(3000);
        QObject::disconnect(c);
        check("a page that can't be saved fails with Storage, not as a failed image link",
              unsaved->hasFailed() && unsaved->error.code == Error::Storage && !linkFailed);
    }
    {
        DownloadQueue queue(&nm, QStringList(), 2, nullptr, false);
        queue.start();
        QElapsedTimer t;
        t.start();
        bool ok = queue.awaitCompletion();
        check("empty queue doesn't hang", ok && t.elapsed() < 100);

        bool cancel = false;
        int done = 0;
        DownloadQueue queue2(
            &nm, {base + "/delay/0.2", base + "/delay/0.2", base + "/delay/0.2", base + "/delay/0.2"}, 1,
            [&](QSharedPointer<DownloadBufferJob>)
            {
                if (++done == 1)
                    cancel = true;
            },
            false);
        queue2.setCancellationToken(&cancel);
        queue2.start();
        bool ok2 = queue2.awaitCompletion();
        check("cancelled queue counts one error", !ok2 && queue2.errors == 1 && done == 1);
        check("finished queue doesn't hang", !queue2.awaitCompletion());
    }
    {
        QString dir = CONF.cacheDir + "jobtest/";
        // the same file twice: both get the same job
        FileDownloadDescriptor same(ImageLink::fromUrl(base + "/image/10x11"), dir + "shared.jpg");
        DownloadQueue queue(&nm, {same, same}, 2, false);
        queue.start();
        bool done = awaitSignal(&queue, 3000, &DownloadQueue::allCompleted);
        check("two downloads with the same job both finish",
              done && queue.completed == 2 && queue.errors == 0 && QFile::exists(dir + "shared.jpg"));

        FileDownloadDescriptor slow(ImageLink::fromUrl(base + "/delay/2"), dir + "slow.jpg");
        FileDownloadDescriptor fast(ImageLink::fromUrl(base + "/image/10x12"), dir + "fast.jpg");
        DownloadQueue one(&nm, {slow, fast}, 1, false);
        one.start();
        one.releaseRunning();
        QElapsedTimer t;
        t.start();
        bool next = awaitSignal(&one, 4000, &DownloadQueue::allCompleted);
        check("released downloads go on without the queue, the next ones start",
              next && t.elapsed() < 1500 && one.completed == 1 && one.totalJobs == 1 &&
                  nm.isDownloading(slow.path));
        // the released one is the only reply, a new download would send another
        int replies = DownloadJobBase::activeReplies();
        auto released = nm.downloadAsScaledImage(slow.image, slow.path);
        bool reused = replies == 1 && DownloadJobBase::activeReplies() == 1;
        released->await(4000);
        check("a released download is reused", reused && released->isFinished());
    }
    {
        nm.connected = true;
        DownloadRequest r;
        r.url = "http://127.0.0.1:1/";
        r.maxRetries = 0;
        auto job = nm.download(r);
        bool offline = false;
        QObject::connect(job.get(), &DownloadJobBase::downloadError,
                         [&]() { offline = nm.mayBeOffline(job->error); });
        job->await(3000);
        // the desktop is always connected
        QElapsedTimer t;
        t.start();
        while (nm.mayBeOffline(job->error) && t.elapsed() < 3000)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        check("no answer: the connection is checked, the error may be from being offline until then",
              job->error.code == Error::Network && offline && nm.connected && !nm.mayBeOffline(job->error));
        nm.connected = false;
    }
    {
        // a connect that fails (the desktop's check fails with UMR_OFFLINE)
        qputenv("UMR_OFFLINE", "1");
        nm.connectWifiAsync();
        auto waiting = nm.download(request("/final"));
        bool waited = !waiting->isFinished();
        waiting->await(3000);
        check("a download while the connect runs waits for it, it fails without a request when it fails",
              waited && waiting->hasFailed() && waiting->error.code == Error::Offline && nm.isOffline());

        int forgotten = 0;
        // (the connection ends with the block)
        QObject scope;
        QObject::connect(&nm, &NetworkManager::imageDownloadFailed, &scope, [&forgotten]() { forgotten++; });
        auto job = nm.download(request("/final"));
        QString path = CONF.cacheDir + "jobtest/offline.jpg";
        auto image = nm.downloadAsScaledImage(ImageLink::fromUrl(base + "/image/10x12"), path);
        bool failedAtOnce = job->hasFailed() && image->hasFailed();
        image->await(1000);
        check("offline the downloads fail at once without a request, the image link stays",
              failedAtOnce && job->error.code == Error::Offline && image->error.code == Error::Offline &&
                  nm.mayBeOffline(job->error) && !QFile::exists(path) && forgotten == 0);

        // (e.g. a script's request:restart())
        job->restart();
        bool restartFailedAtOnce = job->hasFailed();
        job->await(1000);
        check("offline a restart fails at once without a request too",
              restartFailedAtOnce && job->error.code == Error::Offline);

        // a file that is there needs no request
        QString there = CONF.cacheDir + "jobtest/there.jpg";
        QDir().mkpath(QFileInfo(there).path());
        QFile file(there);
        (void)file.open(QIODevice::WriteOnly);
        file.close();
        auto existing = nm.downloadAsScaledImage(ImageLink::fromUrl(base + "/image/10x12"), there);
        check("offline the download of a file that is there completes", existing->await(1000));

        qunsetenv("UMR_OFFLINE");
        nm.connectWifiAsync();
        auto resumed = nm.download(request("/final"));
        int replies = DownloadJobBase::activeReplies();
        job->restart();
        bool restartWaited = !job->isFinished() && DownloadJobBase::activeReplies() == replies;
        check("connected again, a download that waited for the connect completes",
              resumed->await(3000) && resumed->text() == "final" && !nm.isOffline());
        check("a restart during the connect waits for it too",
              restartWaited && job->await(3000) && job->text() == "final");
        nm.connected = false;
    }
    {
        // A server that keeps its connections open (HTTP/1.1, like the sites with HTTP/2), Qt sends the next
        // requests on them. The ones from before the WiFi was off go dead: they stay open without an answer, like
        // after a suspend on the Kobo.
        const QByteArray answer = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
        int connections = 0;
        QList<QTcpSocket *> dead;
        QTcpServer server;
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection,
                         [&]()
                         {
                             while (auto socket = server.nextPendingConnection())
                             {
                                 connections++;
                                 QObject::connect(socket, &QTcpSocket::readyRead, socket,
                                                  [&dead, &answer, socket]()
                                                  {
                                                      socket->readAll();
                                                      if (!dead.contains(socket))
                                                          socket->write(answer);
                                                  });
                             }
                         });
        auto fetch = [&]()
        {
            DownloadRequest r;
            r.url = QString("http://127.0.0.1:%1/").arg(server.serverPort());
            r.timeout = 3000;
            auto job = nm.download(r);
            return job->await() && job->text() == "ok";
        };
        auto killConnections = [&]() { dead = server.findChildren<QTcpSocket *>(); };

        bool reused = fetch() && fetch() && connections == 1;
        // a suspend
        killConnections();
        nm.disconnectWifiAsync();
        awaitSignal(&nm, 3000, &NetworkManager::wifiDisconnectFinished);
        nm.connectWifiAsync();
        awaitSignal(&nm, 3000, &NetworkManager::wifiConnectFinished);
        check("the connections from before the WiFi was off aren't used again",
              reused && fetch() && connections == 2);

        // the WiFi was lost meanwhile, the connect switches it on again (the desktop's check fails while it is
        // off with UMR_WIFI_DELAY)
        killConnections();
        qputenv("UMR_WIFI_DELAY", "0");
        Device::get().disableWifi();
        auto running = nm.download(request("/delay/1"));
        nm.connectWifiAsync();
        awaitSignal(&nm, 3000, &NetworkManager::wifiConnectFinished);
        qunsetenv("UMR_WIFI_DELAY");
        check("nor the ones from before a connect switched the WiFi on, a download on one is tried again",
              fetch() && connections == 3 && running->await(3000) && running->text() == "late");

        // a standby (the WiFi stays on): longer than Qt keeps them, they could have died meanwhile
        nm.standbyEnded(30 * 1000);
        bool kept = fetch() && connections == 3;
        killConnections();
        nm.standbyEnded(3 * 60 * 1000);
        check("a short standby keeps the connections, after a long one they aren't used again",
              kept && fetch() && connections == 4);
        nm.connected = false;
    }
    {
        int during = -1;
        QTimer::singleShot(50, [&during]() { during = DownloadJobBase::activeReplies(); });
        DownloadJobBase::waitMs(200);
        check("a pause counts as activity until it ends", during == 1 && DownloadJobBase::activeReplies() == 0);

        auto job = nm.download(request("/delay/1"));
        int whileWaiting = -1;
        // the timer ends with the block, also when the download ends early
        QObject scope;
        QTimer::singleShot(300, &scope, [&whileWaiting]() { whileWaiting = DownloadJobBase::activeReplies(); });
        job->await();
        check("await holds activity besides its reply", whileWaiting == 2 && DownloadJobBase::activeReplies() == 0);
    }
    {
        DownloadRequest r = request("/file/start");
        r.maxBytes = 4096;
        auto job = nm.download(r);
        check("maxBytes: the start of the body", job->await() && job->buffer.size() == 4096);
    }

    // --- Task
    {
        auto text = fetchText(&nm, base + "/final").wait();
        check("a task waits for its download, wait() gets the result", text && *text == "final");

        auto failed = fetchText(&nm, base + "/status/404").wait();
        check("a failed download is the error of the task", !failed && failed.error().code == Error::Http &&
                                                                 failed.error().httpStatus == 404);

        QElapsedTimer t;
        t.start();
        auto sum = fetchTwo(&nm, base + "/delay/0.3", base + "/delay/0.3").wait();
        check("tasks run at the same time", sum == 8 && t.elapsed() < 550);

        int counter = 0;
        countLater(&counter, 50);
        t.restart();
        while (counter == 0 && t.elapsed() < 2000)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
        check("a task finishes without being kept", counter == 1);

        auto task = fetchText(&nm, base + "/delay/0.1");
        QString late, now;
        task.then([&](const Result<QString> &r) { late = r.value_or("error"); });
        check("then: not before it finished", late.isEmpty() && !task.isFinished());
        (void)task.wait();
        task.then([&](const Result<QString> &r) { now = r.value_or("error"); });
        check("then: when it finished, right away for a finished one", late == "late" && now == "late");

        t.restart();
        bool done = waitAtMost(&nm, base + "/delay/1", 200).wait();
        check("waitFor goes on after its limit", !done && t.elapsed() < 600);

        check("anyFinished goes on with the first one",
              firstOfTwo(&nm, base + "/delay/1", base + "/final").wait());

        check("co_await of a queue", awaitQueue(&nm, {base + "/final", base + "/delay/0.2"}).wait() &&
                                         !awaitQueue(&nm, {base + "/final", base + "/status/404"}).wait());

        int during = -1;
        QObject scope;
        QTimer::singleShot(100, &scope, [&during]() { during = DownloadJobBase::activeReplies(); });
        (void)fetchText(&nm, base + "/delay/0.3").wait();
        check("waiting for a task holds activity", during >= 2);

        // the downloads that the tests left behind
        t.restart();
        while (DownloadJobBase::activeReplies() > 0 && t.elapsed() < 3000)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
    }

    check("no active replies at the end", DownloadJobBase::activeReplies() == 0);
    return failures;
}

