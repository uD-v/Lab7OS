// Точка входу GUI-клієнта.
//   ./ideaboard_gui                      — вікно з портом 50707 і ID A
//   ./ideaboard_gui --port 50707 --id B  — підставити значення у панель підключення
#include "main_window.h"

#include <QApplication>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    int port = 50707;
    QString id = "A";
    const QStringList args = app.arguments();
    for (int i = 1; i + 1 < args.size(); i += 2) {
        if (args[i] == "--port") port = args[i + 1].toInt();
        else if (args[i] == "--id") id = args[i + 1];
    }

    MainWindow window(static_cast<quint16>(port), id);
    window.show();
    return app.exec();
}
