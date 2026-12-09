#include "qt_client.h"

namespace {
QStringList toQt(const std::vector<std::string>& v) {
    QStringList out;
    for (const auto& s : v) out << QString::fromStdString(s);   // UTF-8 → QString
    return out;
}
std::vector<std::string> toStd(const QStringList& l) {
    std::vector<std::string> out;
    for (const auto& s : l) out.push_back(s.toStdString());
    return out;
}
void setErr(QString* error, const std::string& e) {
    if (error) *error = QString::fromStdString(e);
}
}  // namespace

QtClient::QtClient(QObject* parent) : QObject(parent) {
    journal_.open("client");
    core_.set_journal(&journal_);

    // Ці лямбди виконуються в ПОТОЦІ-ЧИТАЧІ. Вони лише випромінюють сигнали;
    // Qt доставить їх у потік, де живуть отримувачі (UI-потік), через чергу подій.
    core_.on_response = [this](const ib::Response& r) {
        emit responseReceived(r.id, r.ok, r.ok ? QString() : QString(ib::to_string(r.code)),
                              toQt(r.data));
    };
    core_.on_event = [this](const ib::Event& e) {
        emit eventReceived(QString::fromStdString(e.type), toQt(e.data));
    };
    core_.on_disconnected = [this](const std::string& reason) {
        emit disconnected(QString::fromStdString(reason));
    };
}

QtClient::~QtClient() {
    // Закрити й дочекатися потоку-читача ТУТ, поки об'єкт ще цілий:
    // інакше читач міг би випромінити сигнал уже напівзнищеного QObject.
    core_.close();
}

bool QtClient::connectToServer(quint16 port, const QString& clientId, QString* error) {
    ib::ClientCore::HelloInfo info;
    std::string err;
    if (!core_.connect(port, clientId.toStdString(), info, err)) {
        setErr(error, err);
        return false;
    }
    emit connected(info.server_pid, QString::fromStdString(info.phase), info.remaining_ms);
    return true;
}

qint64 QtClient::sendRequest(const QString& op, const QStringList& args, QString* error) {
    std::string err;
    long long id = core_.request(op.toStdString(), toStd(args), err);
    if (id == 0) setErr(error, err);
    return id;
}

qint64 QtClient::start(int ideasMs, int voteMs, QString* error) {
    return sendRequest("START", {QString::number(ideasMs), QString::number(voteMs)}, error);
}
qint64 QtClient::addIdea(const QString& ideaId, const QString& text, QString* error) {
    return sendRequest("ADD", {ideaId, text}, error);
}
qint64 QtClient::vote(const QString& ideaId, QString* error) {
    return sendRequest("VOTE", {ideaId}, error);
}
qint64 QtClient::list(QString* error) { return sendRequest("LIST", {}, error); }
qint64 QtClient::results(QString* error) { return sendRequest("RESULTS", {}, error); }
qint64 QtClient::probe(const QString& token, QString* error) {
    return sendRequest("PROBE", {token}, error);
}

bool QtClient::sendRaw(const QString& line, QString* error) {
    std::string err;
    if (!core_.send_raw(line.toStdString(), err)) {
        setErr(error, err);
        return false;
    }
    return true;
}

void QtClient::quit() { core_.quit(); }
