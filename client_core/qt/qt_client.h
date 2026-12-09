#pragma once
// QtClient — Qt-обгортка над ClientCore для GUI (Фронт-2).
//
// Мережа — та сама POSIX-реалізація ClientCore (socket/connect/send/recv/poll).
// QTcpSocket тут свідомо НЕ використовується: за умовою лаби IPC має бути
// на нативних API, інакше його не зарахують.
//
// Навіщо обгортка: колбеки ClientCore приходять із потоку-читача, а віджети
// Qt можна чіпати лише з UI-потоку. QtClient перетворює колбеки на СИГНАЛИ.
// Об'єкт QtClient живе в UI-потоці, сигнал випромінюється з потоку-читача,
// тож Qt::AutoConnection автоматично стає Qt::QueuedConnection: слот GUI
// виконається в UI-потоці через цикл подій. Віджети в слотах змінювати МОЖНА.
//
// ПАСТКА: лямбду під'єднуйте З ОБ'ЄКТОМ-КОНТЕКСТОМ (третій аргумент):
//   connect(client, &QtClient::eventReceived, this, [=](...){ ... });   // UI-потік ✔
//   connect(client, &QtClient::eventReceived, [=](...){ ... });         // потік-читач ✘
// Без контексту Qt не знає, в якому потоці виконувати лямбду, і викликає її
// одразу (DirectConnection) — тобто в потоці-читачі, де віджети чіпати не можна.
//
// Приклад (у MainWindow):
//   client = new QtClient(this);
//   connect(client, &QtClient::eventReceived, this, &MainWindow::onEvent);
//   connect(client, &QtClient::responseReceived, this, &MainWindow::onResponse);
//   connect(client, &QtClient::disconnected, this, &MainWindow::onDisconnected);
//   QString err;
//   if (!client->connectToServer(50707, "A", &err)) QMessageBox::warning(this, "IdeaBoard", err);
//   client->vote("I3");     // відповідь прийде в onResponse(id, ok, code, data)

#include "client_core.h"

#include <QObject>
#include <QString>
#include <QStringList>

class QtClient : public QObject {
    Q_OBJECT
public:
    explicit QtClient(QObject* parent = nullptr);
    ~QtClient() override;   // закриває з'єднання без QUIT і чекає потік-читач

    // Підключитися і виконати HELLO. Блокує виклик до відповіді на HELLO
    // (на loopback — мілісекунди; максимум 10 с). При успіху також emit connected().
    bool connectToServer(quint16 port, const QString& clientId, QString* error = nullptr);

    // Асинхронний запит: повертає request_id (>0) або 0 (причина — в error,
    // напр. «попередній запит ще без відповіді» — кнопки варто блокувати до відповіді).
    qint64 sendRequest(const QString& op, const QStringList& args = {}, QString* error = nullptr);

    // Зручні обгортки над sendRequest
    qint64 start(int ideasMs, int voteMs, QString* error = nullptr);
    qint64 addIdea(const QString& ideaId, const QString& text, QString* error = nullptr);
    qint64 vote(const QString& ideaId, QString* error = nullptr);
    qint64 list(QString* error = nullptr);
    qint64 results(QString* error = nullptr);
    qint64 probe(const QString& token, QString* error = nullptr);

    // Поле «сира команда» для T4: рядок іде в сокет як є.
    bool sendRaw(const QString& line, QString* error = nullptr);

    // QUIT + закриття. Блокує до відповіді на QUIT (максимум ~10 с).
    void quit();

    bool isConnected() const { return core_.is_connected(); }
    QString clientId() const { return QString::fromStdString(core_.client_id()); }

signals:
    void connected(qint64 serverPid, const QString& phase, qint64 remainingMs);
    // ok == false → errorCode: BAD_REQUEST … BUSY від сервера, або локальні TIMEOUT / DISCONNECTED.
    // data — поля після OK, напр. для VOTE {"2/3"}, для LIST {"VOTING","15000","I1|A|текст,..."}.
    void responseReceived(qint64 requestId, bool ok, const QString& errorCode,
                          const QStringList& data);
    // type: PHASE ({"VOTING","20000"}), IDEA ({"I2","B","текст"}), RESULT_READY ({})
    void eventReceived(const QString& type, const QStringList& data);
    void disconnected(const QString& reason);

private:
    ib::ClientCore core_;
    ib::Journal journal_;
};
