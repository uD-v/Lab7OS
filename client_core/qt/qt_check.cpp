// qt_check — перевірка QtClient без вікон: підключитися, PROBE + LIST,
// переконатися, що слоти виконуються в головному (UI) потоці, і вийти.
//   ./qt_check --port 50707 --id C
#include "qt_client.h"

#include <QCoreApplication>
#include <QThread>
#include <QTimer>
#include <cstdio>

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    quint16 port = 50707;
    QString id = "C";
    const QStringList a = app.arguments();
    for (int i = 1; i + 1 < a.size(); i += 2) {
        if (a[i] == "--port") port = static_cast<quint16>(a[i + 1].toUInt());
        if (a[i] == "--id") id = a[i + 1];
    }

    QtClient client;
    int answers = 0;
    bool all_in_main = true;

    QObject::connect(&client, &QtClient::eventReceived, &app, [&](const QString& t, const QStringList& d) {
        all_in_main &= QThread::currentThread() == app.thread();
        std::printf("EVT %s %s\n", qPrintable(t), qPrintable(d.join(';')));
    });
    QObject::connect(&client, &QtClient::responseReceived, &app,
                     [&](qint64 rid, bool ok, const QString& code, const QStringList& d) {
        all_in_main &= QThread::currentThread() == app.thread();
        std::printf("RES #%lld %s %s\n", static_cast<long long>(rid), ok ? "OK" : qPrintable(code),
                    qPrintable(d.join(';')));
        if (++answers == 1) client.list();       // наступний запит — після відповіді
        else {
            std::printf("slots in main thread: %s\n", all_in_main ? "yes" : "NO");
            client.quit();
            app.exit(all_in_main ? 0 : 1);
        }
    });

    QString err;
    if (!client.connectToServer(port, id, &err)) {
        std::printf("connect failed: %s\n", qPrintable(err));
        return 1;
    }
    client.probe("qt1");
    QTimer::singleShot(15000, &app, [&] { std::printf("timeout\n"); app.exit(2); });
    return app.exec();
}
