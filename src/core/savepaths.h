// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
//
// Where a file the user saves is put.
//
// Pure string work, deliberately kept out of the message model: the model needs a phone to run
// at all, and the one thing worth being sure of here - that a saved photo lands somewhere the
// Gallery actually looks, and that a folder the user picked by hand is not mangled on the way -
// is exactly the part that can be tested without one.
#ifndef SAVEPATHS_H
#define SAVEPATHS_H

#include <QString>

namespace SavePaths
{
    /// The Images folder that goes with a save folder, for when saved photos are meant to show
    /// up in the Gallery. Empty in, empty out, so the caller can fall back.
    ///
    /// "E:/Symbigram" -> "E:/Images/Symbigram", "C:/Data/Symbigram" -> "C:/Data/Images/Symbigram":
    /// Images sits BESIDE the save folder, because the phone's own Images folder is a top-level
    /// one and that is where the Gallery looks - not inside it, which the Gallery would never see.
    QString galleryDir(const QString &saveFolder);
}

#endif
