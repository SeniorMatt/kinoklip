#pragma once

class QWidget;

namespace kk::support {

/// Ko-fi page of the project (Help > Support Kinoklip on Ko-fi, and the reminder).
inline constexpr const char* kofiUrl = "https://ko-fi.com/seniormatthew";

/// True on the launches that ask for support: the 5th, 10th, 25th and 50th.
bool dueAt(int launch);

/// Counts this launch and returns its number (1 for the first).
int countLaunch();

/// Turns the reminder off for good ("Never remind me again").
void setNeverRemind(bool never);
bool neverRemind();

/// Counts the launch and, on a reminder launch (unless turned off), shows a small window with
/// "Support on Ko-fi", "Not Now" and "Never Remind Me Again". Returns true when it was shown.
bool maybeShow(QWidget* parent);

} // namespace kk::support
