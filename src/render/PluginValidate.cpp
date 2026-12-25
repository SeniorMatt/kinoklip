// SPDX-License-Identifier: GPL-3.0-or-later
// PluginValidate — see PluginValidate.h.
#include "render/PluginValidate.h"

#include "plugins/PluginRegistry.h"
#include "render/PluginShader.h"

#include <QFile>

namespace kk::render {

namespace {

constexpr qint64 kMaxShaderBytes = 256 * 1024;

} // namespace

PluginValidation validatePluginFolder(const QString& dir, bool compile)
{
    PluginValidation v;
    QFile manifestFile(dir + QLatin1Char('/') + QLatin1String(plugins::kManifestFile));
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        v.problems.append({QString::fromLatin1(plugins::kManifestFile),
            QStringLiteral("there is no plugin.json in %1").arg(dir), 0});
        return v;
    }
    const plugins::ParseResult parsed = plugins::parseManifest(manifestFile.readAll());
    v.problems = parsed.problems;
    if (!parsed.ok)
        return v;
    const plugins::PluginManifest& m = parsed.manifest;
    v.pluginId = m.id;
    v.pluginName = m.name;
    plugins::PluginRegistry::checkFiles(dir, m, &v.problems);

    const auto check = [&](const QString& fullId, bool transition, const QString& file,
                           const QString& entry, const QVector<plugins::PluginParam>& params,
                           const QVector<plugins::PluginPass>& passes) {
        ValidatedItem item;
        item.fullId = fullId;
        item.kind = transition ? QStringLiteral("transition") : QStringLiteral("effect");
        item.file = file;
        item.desktop = item.gles = QStringLiteral("skipped");
        const auto read = [&](const QString& name, QString* text) {
            QFile f(dir + QLatin1Char('/') + name);
            if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxShaderBytes)
                return false;
            *text = QString::fromUtf8(f.readAll());
            return true;
        };
        plugins::PluginShaderSpec whole;
        whole.fullId = fullId;
        whole.pluginId = m.id;
        whole.transition = transition;
        whole.entry = entry;
        whole.params = params;
        whole.file = file;
        for (const plugins::PluginPass& pass : passes) {
            plugins::PluginShaderPass out {pass.file, {}, pass.name, pass.scale, pass.repeat};
            if (!read(pass.file, &out.source)) {
                v.items.append(item);
                return; // checkFiles() already said why
            }
            whole.passes.append(out);
        }
        if (passes.isEmpty() && !read(file, &whole.source)) {
            v.items.append(item);
            return;
        }
        for (const plugins::PluginShaderSpec& spec : pluginshader::passSpecs(whole)) {
        const QVector<plugins::Problem> lint = pluginshader::lint(spec);
        v.problems += lint;
        if (compile) {
            const pluginshader::CompileCheck desktop
                = pluginshader::compileOnContext(spec, GlApi::Desktop);
            const pluginshader::CompileCheck es = pluginshader::compileOnContext(spec, GlApi::Gles);
            const auto report
                = [&](const pluginshader::CompileCheck& c, QString* state, const char* name) {
                      if (!c.attempted) {
                          if (state->isEmpty() || *state != QLatin1String("error"))
                              *state = QStringLiteral("skipped");
                          if (v.note.isEmpty())
                              v.note = QStringLiteral("%1: %2").arg(QLatin1String(name), c.note);
                          return;
                      }
                      if (*state != QLatin1String("error"))
                          *state = c.compiled ? QStringLiteral("ok") : QStringLiteral("error");
                      for (plugins::Problem p : c.problems) {
                          p.message = QStringLiteral("[%1] %2").arg(QLatin1String(name), p.message);
                          // The lint usually said the same: keep the compiler's text once.
                          v.problems.append(p);
                      }
                  };
            report(desktop, &item.desktop, "OpenGL 3.3");
            report(es, &item.gles, "OpenGL ES 3.0");
        }
        }
        v.items.append(item);
    };
    for (const plugins::PluginEffectDef& e : m.effects)
        check(e.fullId, false, e.file, e.entry, e.params, e.passes);
    for (const plugins::PluginTransitionDef& t : m.transitions)
        check(t.fullId, true, t.file, {}, t.params, {});

    v.valid = true;
    for (const plugins::Problem& p : std::as_const(v.problems))
        v.valid &= p.warning;
    for (const ValidatedItem& item : std::as_const(v.items))
        v.valid &= item.desktop != QLatin1String("error") && item.gles != QLatin1String("error");
    return v;
}

} // namespace kk::render
