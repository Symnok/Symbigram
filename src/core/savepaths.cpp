// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
#include "savepaths.h"

#include <QDir>

namespace SavePaths
{

QString galleryDir(const QString &saveFolder)
{
    QString f = QDir::fromNativeSeparators(saveFolder.trimmed());
    while (f.endsWith(QLatin1Char('/'))) f.chop(1);
    if (f.isEmpty()) return QString();

    const int slash = f.lastIndexOf(QLatin1Char('/'));
    // A drive root such as "E:" has no parent to put Images beside, so it goes beneath.
    if (slash <= 0) return f + QLatin1String("/Images/Symbigram");

    const QString parent = f.left(slash);
    const QString leaf = f.mid(slash + 1);
    // Already the Images folder, or already somewhere inside it: nesting "Images/Images" would
    // be the one place the Gallery does not look, and a folder the user chose inside Images is
    // where they wanted their pictures anyway.
    if (leaf.compare(QLatin1String("Images"), Qt::CaseInsensitive) == 0)
        return f + QLatin1String("/Symbigram");
    if (f.contains(QLatin1String("/Images/"), Qt::CaseInsensitive)) return f;

    return parent + QLatin1String("/Images/") + leaf;
}

}
