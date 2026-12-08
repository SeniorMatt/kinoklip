// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/GradeVersions.h"

#include <QCoreApplication>

namespace kk::gradeversions {

namespace {

QString defaultName(int n)
{
    return QCoreApplication::translate("kk::GradeVersions", "Version %1").arg(n);
}

/// The clip's versions with the one in use brought up to date (a clip that has none gets "Version 1").
void materialize(ClipData& clip)
{
    if (clip.gradeVersions.isEmpty()) {
        clip.gradeVersions.append({defaultName(1), clip.grade});
        clip.gradeVersion = 0;
    }
    clip.gradeVersion = std::clamp(clip.gradeVersion, 0, int(clip.gradeVersions.size()) - 1);
    clip.gradeVersions[clip.gradeVersion].grade = clip.grade;
}

QString freshName(const ClipData& clip)
{
    for (int n = 1;; ++n) {
        const QString name = defaultName(n);
        bool taken = false;
        for (const GradeVersion& v : clip.gradeVersions)
            taken = taken || v.name == name;
        if (!taken)
            return name;
    }
}

} // namespace

QStringList names(const ClipData& clip)
{
    if (clip.gradeVersions.isEmpty())
        return {defaultName(1)};
    QStringList out;
    for (const GradeVersion& v : clip.gradeVersions)
        out << v.name;
    return out;
}

int current(const ClipData& clip)
{
    return clip.gradeVersions.isEmpty()
        ? 0
        : std::clamp(clip.gradeVersion, 0, int(clip.gradeVersions.size()) - 1);
}

int add(ClipData& clip, bool copyCurrent)
{
    materialize(clip);
    GradeVersion v {freshName(clip), copyCurrent ? clip.grade : ClipGrade {}};
    clip.gradeVersions.append(v);
    clip.gradeVersion = int(clip.gradeVersions.size()) - 1;
    clip.grade = v.grade;
    return clip.gradeVersion;
}

bool select(ClipData& clip, int index)
{
    if (clip.gradeVersions.isEmpty() || index < 0 || index >= clip.gradeVersions.size()
        || index == current(clip))
        return false;
    materialize(clip);
    clip.gradeVersion = index;
    clip.grade = clip.gradeVersions[index].grade;
    return true;
}

bool rename(ClipData& clip, int index, const QString& name)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || index < 0)
        return false;
    materialize(clip);
    if (index >= clip.gradeVersions.size())
        return false;
    for (int i = 0; i < clip.gradeVersions.size(); ++i)
        if (i != index && clip.gradeVersions[i].name == trimmed)
            return false;
    clip.gradeVersions[index].name = trimmed;
    return true;
}

bool remove(ClipData& clip, int index)
{
    if (clip.gradeVersions.size() < 2 || index < 0 || index >= clip.gradeVersions.size())
        return false;
    materialize(clip);
    const int now = clip.gradeVersion;
    clip.gradeVersions.removeAt(index);
    if (index == now) {
        clip.gradeVersion = std::max(0, index - 1);
        clip.grade = clip.gradeVersions[clip.gradeVersion].grade;
    } else if (index < now) {
        clip.gradeVersion = now - 1;
    }
    // One version left: the clip is back to the plain state.
    if (clip.gradeVersions.size() == 1 && clip.gradeVersions.first().name == defaultName(1)) {
        clip.gradeVersions.clear();
        clip.gradeVersion = 0;
    }
    return true;
}

} // namespace kk::gradeversions
