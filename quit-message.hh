// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QMessageBox>
#include <QTimer>

inline void showDoomQuitMessage()
{
    QMessageBox message(QMessageBox::NoIcon, QStringLiteral("Geant4Doom"),
                        QStringLiteral("Get outta here and go back to your boring programs."),
                        QMessageBox::Ok);
    QTimer::singleShot(4000, &message, &QDialog::accept);
    message.exec();
}
