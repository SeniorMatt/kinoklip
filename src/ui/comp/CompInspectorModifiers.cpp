// SPDX-License-Identifier: GPL-3.0-or-later
// CompInspector: parameter modifiers (spec 119): the right-click menu of a number row (Modify
// With, Connect To, Publish, Remove), formulas typed into value fields, and the Modifiers
// sections that show the controls of every modifier of the node.
#include "compositing/tracking/TrackLink.h"
#include "core/CompGroups.h"
#include "core/CompLinks.h"
#include "core/Expression.h"
#include "core/Modifiers.h"
#include "core/NodeRegistry.h"
#include "core/TextExpression.h"
#include "ui/comp/CompAdapter.h"
#include "ui/comp/CompInspector.h"
#include "ui/comp/CompSession.h"
#include "ui/common/Metrics.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ParamRows.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QCursor>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

namespace kk {

namespace {

const CompNode* shown(const CompSession* s, quint64 id)
{
    return s ? s->composition().node(id) : nullptr;
}

void say(const QString& text)
{
    QToolTip::showText(QCursor::pos(), text);
}

QString linkProblem(complinks::LinkError e)
{
    switch (e) {
    case complinks::LinkError::ToItself:
        return QCoreApplication::translate("CompInspector", "A parameter cannot be connected to itself");
    case complinks::LinkError::Cycle:
        return QCoreApplication::translate(
            "CompInspector", "That would make a circle: the other parameter already reads this one");
    case complinks::LinkError::NotNumber:
        return QCoreApplication::translate("CompInspector", "Only number parameters can be connected");
    default:
        return QCoreApplication::translate("CompInspector", "That parameter no longer exists");
    }
}

} // namespace

QString CompInspector::partnerKey(const QString& key) const
{
    const CompNode* n = shown(m_session, m_node);
    return n ? complinks::pointPartner(*n, key) : QString();
}

QString CompInspector::paramExpression(const ParamRef& ref) const
{
    const CompNode* n = shown(m_session, m_node);
    if (!n)
        return {};
    if (const QString text = textexpr::expressionOf(n->params, ref.key); !text.isEmpty())
        return text;
    const ParamModifier* m = modifiers::first(n->params, ref.key, ModifierKind::Expression);
    return m ? m->text : QString();
}

QString CompInspector::paramModifierNote(const ParamRef& ref) const
{
    const CompNode* n = shown(m_session, m_node);
    if (!n)
        return {};
    if (const QString text = textexpr::expressionOf(n->params, ref.key); !text.isEmpty())
        return tr("Expression: %1").arg(text);
    const auto it = n->params.values.constFind(ref.key);
    if (it == n->params.values.cend())
        return {};
    QStringList parts;
    for (const ParamModifier& m : it->modifiers) {
        if (m.kind == ModifierKind::Publish)
            continue;
        if (m.kind == ModifierKind::Connect) {
            const CompNode* t = m_session->composition().node(m.targetNode);
            parts.append(tr("Connected to %1").arg(t ? t->name + QStringLiteral(" > ") + complinks::paramLabel(*t, m.targetKey) : tr("(missing)")));
        } else if (m.kind == ModifierKind::Expression) {
            parts.append(tr("Expression: %1").arg(m.text));
        } else {
            parts.append(modifiers::kindName(m.kind));
        }
    }
    return parts.join(QStringLiteral("\n"));
}

void CompInspector::setParamExpression(
    const ParamRef& ref, const ParamDescriptor& desc, const QString& text)
{
    if (!m_session || !m_node)
        return;
    const CompNode* n = shown(m_session, m_node);
    if (!n || n->locked)
        return;
    const QString trimmed = text.trimmed();
    if (desc.type == ParamType::String) {
        // A text parameter: the formula gives text (core/TextExpression.h).
        if (!trimmed.isEmpty()) {
            QString error;
            if (!textexpr::Program::compile(trimmed, &error)) {
                say(error);
                return;
            }
        }
        const quint64 nodeId = m_node;
        const QString key = ref.key;
        m_session->edit(tr("Expression"), [&](Composition& c) {
            CompNode* node = c.node(nodeId);
            if (!node || textexpr::expressionOf(node->params, key) == trimmed)
                return false;
            textexpr::setExpression(node->params, key, trimmed);
            return true;
        });
        return;
    }
    if (!trimmed.isEmpty()) {
        QString error;
        if (!expr::Program::compile(trimmed, &error)) {
            say(error);
            return;
        }
    }
    const quint64 id = m_node;
    const QString key = ref.key;
    bool circular = false;
    const bool done = m_session->edit(tr("Expression"), [&](Composition& c) {
        CompNode* node = c.node(id);
        if (!node)
            return false;
        const ParamModifier* old = modifiers::first(node->params, key, ModifierKind::Expression);
        if (trimmed.isEmpty()) {
            if (!old)
                return false;
            const QString oldId = old->id;
            return modifiers::remove(node->params, key, oldId);
        }
        Composition trial = c;
        CompNode* tn = trial.node(id);
        QString mid = old ? old->id : modifiers::add(tn->params, key, ModifierKind::Expression);
        modifiers::find(tn->params, key, mid)->text = trimmed;
        if (complinks::dependsOn(trial, {id, key}, {id, key})) {
            circular = true;
            return false;
        }
        if (!old)
            mid = modifiers::add(node->params, key, ModifierKind::Expression);
        else
            mid = old->id;
        modifiers::find(node->params, key, mid)->text = trimmed;
        return true;
    });
    if (circular)
        say(tr("That would make a circle: the formula reads a parameter that reads this one"));
    (void)done;
}

void CompInspector::fillTextMenu(
    const CompNode& n, const ParamRef& ref, const ParamDescriptor& desc, QMenu& menu)
{
    menu.setToolTipsVisible(true);
    const QString key = ref.key;
    const bool has = !textexpr::expressionOf(n.params, key).isEmpty();
    const auto add = [&](const QString& label, const QString& tip, const QString& name,
                         const QString& formula) {
        QAction* a = menu.addAction(label);
        a->setToolTip(tip);
        a->setObjectName(name);
        connect(a, &QAction::triggered, this,
            [this, ref, desc, formula] { setParamExpression(ref, desc, formula); });
    };
    QString quoted = n.params.staticValue(key, desc.defStatic).toString();
    quoted.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    quoted.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    add(tr("Expression"),
        tr("Makes the text a formula, like \"Frame \" .. time. In the field, a text that starts with = is a formula"),
        QStringLiteral("textexpr:expression"), QStringLiteral("\"%1\" .. time").arg(quoted));
    add(tr("Time Code"), tr("Shows the timecode of the timeline at the current frame"),
        QStringLiteral("textexpr:timecode"), QStringLiteral("timecode()"));
    add(tr("Text Timer"), tr("A countdown from 10 seconds; change the number or use \"up\" for a clock"),
        QStringLiteral("textexpr:timer"), QStringLiteral("timer(10, \"down\")"));
    if (has) {
        menu.addSeparator();
        add(tr("Remove Expression"), tr("Goes back to the text typed in the field"),
            QStringLiteral("textexpr:remove"), QString());
    }
}

void CompInspector::fillParamMenu(const ParamRef& ref, const ParamDescriptor& desc, QMenu& menu)
{
    const CompNode* n = shown(m_session, m_node);
    if (n && !n->locked && desc.type == ParamType::String && !textexpr::isExpressionKey(ref.key)) {
        fillTextMenu(*n, ref, desc, menu);
        return;
    }
    if (!n || n->locked || !desc.isScalar() || modifiers::isControlKey(ref.key))
        return;
    menu.setToolTipsVisible(true);
    m_session->setActiveParam(n->id, ref.key);
    const quint64 id = n->id;
    const QString key = ref.key;
    const QString partner = partnerKey(key);

    // Modify With
    QMenu* modify = menu.addMenu(tr("Modify With"));
    modify->setToolTipsVisible(true);
    modify->menuAction()->setToolTip(tr("Changes the value over time or by a formula"));
    const auto addKind = [&](ModifierKind kind, const QString& text, bool) {
        QAction* a = modify->addAction(text);
        a->setToolTip(modifiers::kindDescription(kind));
        a->setObjectName(QStringLiteral("modify:") + modifierKindId(kind));
        connect(a, &QAction::triggered, this,
            [this, id, key, kind] { m_session->addModifier(id, key, kind); });
        return a;
    };
    addKind(ModifierKind::Perturb, tr("Perturb"), true);
    addKind(ModifierKind::Wiggle, tr("Wiggle"), true);
    addKind(ModifierKind::Offset, tr("Offset"), false);
    {
        QAction* a = addKind(ModifierKind::Expression, tr("Expression"), false);
        if (modifiers::first(n->params, key, ModifierKind::Expression))
            a->setEnabled(false);
    }
    addKind(ModifierKind::Cycle, tr("Cycle"), false);
    if (!partner.isEmpty()
        && !modifiers::first(n->params, key, ModifierKind::Path)) {
        addKind(ModifierKind::Path, tr("XY Path"), true);
    }

    // Connect To
    QMenu* connectMenu = menu.addMenu(tr("Connect To"));
    connectMenu->setToolTipsVisible(true);
    connectMenu->menuAction()->setToolTip(tr("Makes this value follow another node's parameter"));
    const Composition& comp = m_session->composition();
    const auto connectAction = [&](QMenu* into, const QString& text, quint64 node, const QString& tkey) {
        QAction* a = into->addAction(text);
        connect(a, &QAction::triggered, this, [this, id, key, node, tkey] {
            complinks::LinkError error = complinks::LinkError::None;
            m_session->edit(tr("Connect To"), [&](Composition& c) {
                error = complinks::connectParam(c, id, key, {node, tkey});
                return error == complinks::LinkError::None;
            });
            if (error != complinks::LinkError::None)
                say(linkProblem(error));
        });
    };
    const QVector<complinks::PublishedParam> pubs = complinks::published(comp);
    if (!pubs.isEmpty()) {
        QMenu* published = connectMenu->addMenu(tr("Published Values"));
        for (const complinks::PublishedParam& p : pubs) {
            if (p.node == id && p.key == key)
                continue;
            connectAction(published, p.label, p.node, p.key);
        }
        if (published->isEmpty())
            connectMenu->removeAction(published->menuAction());
    }
    for (const CompNode& other : comp.nodes) {
        const NodeDescriptor* d = NodeRegistry::instance().find(other.type);
        if (!d)
            continue;
        QMenu* sub = nullptr;
        for (const ParamDescriptor& p : d->params) {
            if (!p.isScalar() || p.hidden || (other.id == id && p.key == key))
                continue;
            if (!sub)
                sub = connectMenu->addMenu(other.name);
            connectAction(sub, p.label, other.id, p.key);
        }
        // Fusion's "Tracker1 > Offset position": a Center X or Y also offers both axes at once
        // (this parameter and its partner follow the other node's Center X and Y together).
        if (sub && !partner.isEmpty() && other.id != id && tracking::isTrackSource(other)
            && (key == nodekeys::CenterX || key == nodekeys::CenterY)) {
            QAction* a = sub->addAction(tr("Position (Center X and Y)"));
            a->setObjectName(QStringLiteral("connect:position"));
            const quint64 otherId = other.id;
            connect(a, &QAction::triggered, this, [this, id, otherId] {
                complinks::LinkError error = complinks::LinkError::None;
                m_session->edit(tr("Connect To"), [&](Composition& c) {
                    for (const QString& k : {nodekeys::CenterX, nodekeys::CenterY}) {
                        error = complinks::connectParam(c, id, k, {otherId, k});
                        if (error != complinks::LinkError::None)
                            return false;
                    }
                    return true;
                });
                if (error != complinks::LinkError::None)
                    say(linkProblem(error));
            });
        }
    }
    if (connectMenu->isEmpty())
        connectMenu->setEnabled(false);

    menu.addSeparator();
    // Publish / Unpublish
    const ParamModifier* pub = modifiers::first(n->params, key, ModifierKind::Publish);
    QAction* publish = menu.addAction(pub ? tr("Unpublish") : tr("Publish"));
    publish->setToolTip(modifiers::kindDescription(ModifierKind::Publish));
    publish->setObjectName(QStringLiteral("modify:publish"));
    connect(publish, &QAction::triggered, this, [this, id, key, pub = pub != nullptr] {
        m_session->edit(pub ? tr("Unpublish") : tr("Publish"), [=](Composition& c) {
            CompNode* node = c.node(id);
            if (!node)
                return false;
            if (pub) {
                const ParamModifier* m = modifiers::first(node->params, key, ModifierKind::Publish);
                if (!m)
                    return false;
                const QString mid = m->id;
                return modifiers::remove(node->params, key, mid);
            }
            modifiers::add(node->params, key, ModifierKind::Publish);
            return true;
        });
    });
    // Remove / Disconnect
    for (const ParamModifier& m : n->params.values.value(key).modifiers) {
        if (m.kind == ModifierKind::Publish)
            continue;
        const QString mid = m.id;
        const bool isLink = m.kind == ModifierKind::Connect;
        QAction* a = menu.addAction(isLink ? tr("Disconnect") : tr("Remove %1").arg(modifiers::kindName(m.kind)));
        a->setToolTip(isLink ? tr("Cuts the link and keeps the value it showed")
                             : tr("Takes this modifier off the parameter"));
        a->setObjectName(QStringLiteral("remove:") + mid);
        connect(a, &QAction::triggered, this, [this, id, key, mid, isLink] {
            const int64_t frame = m_session->compFrame();
            m_session->edit(isLink ? tr("Disconnect") : tr("Remove Modifier"), [=](Composition& c) {
                if (isLink)
                    return complinks::disconnectParam(c, id, key, double(frame));
                CompNode* node = c.node(id);
                return node && modifiers::remove(node->params, key, mid);
            });
        });
    }
}

void CompInspector::buildModifiers(QVBoxLayout* layout, const CompNode& node)
{
    const compadapter::NodeTypeInfo* info = compadapter::nodeType(node.type);
    for (const QString& key : modifiers::modifiedKeys(node.params)) {
        const QString label = info ? complinks::paramLabel(node, key) : key;
        for (const ParamModifier& m : node.params.values.value(key).modifiers) {
            if (m.kind == ModifierKind::Publish)
                continue;
            auto* box = new ParamGroupBox(tr("%1: %2").arg(label, modifiers::kindName(m.kind)));
            box->setObjectName(QStringLiteral("CompModifier:") + m.id);
            const QString mid = m.id;
            const quint64 nodeId = node.id;
            const int64_t unused = 0;
            (void)unused;
            // Remove (and Disconnect for a link) in the header.
            QToolButton* remove = box->addHeaderButton(InspectorGlyph::Remove,
                m.kind == ModifierKind::Connect ? tr("Disconnect: cut the link and keep the value it showed")
                                                : tr("Remove this modifier"));
            remove->setObjectName(QStringLiteral("CompModifierRemove:") + mid);
            connect(remove, &QToolButton::clicked, this, [this, nodeId, key, mid, k = m.kind] {
                const int64_t frame = m_session->compFrame();
                m_session->edit(tr("Remove Modifier"), [=](Composition& c) {
                    if (k == ModifierKind::Connect)
                        return complinks::disconnectParam(c, nodeId, key, double(frame));
                    CompNode* n = c.node(nodeId);
                    return n && modifiers::remove(n->params, key, mid);
                });
            });
            QCheckBox* on = box->addEnableToggle();
            on->setObjectName(QStringLiteral("CompModifierEnable:") + mid);
            on->setToolTip(tr("Turns this modifier on or off without removing it"));
            on->setChecked(m.enabled);
            connect(on, &QCheckBox::clicked, this, [this, nodeId, key, mid](bool enabled) {
                m_session->edit(tr("Modifier On / Off"), [=](Composition& c) {
                    CompNode* n = c.node(nodeId);
                    ParamModifier* mod = n ? modifiers::find(n->params, key, mid) : nullptr;
                    if (!mod || mod->enabled == enabled)
                        return false;
                    mod->enabled = enabled;
                    return true;
                });
            });
            if (m.kind == ModifierKind::Expression) {
                auto* edit = new QLineEdit(m.text);
                edit->setObjectName(QStringLiteral("CompModifierFormula:") + mid);
                edit->setPlaceholderText(tr("for example  sin(time / 12) * 40 + n1"));
                edit->setToolTip(tr("The formula. Variables: time, value (the value without the "
                                    "expression), n1 to n3, pi, e. Other parameters: Node.Parameter "
                                    "(Blur1.Size) or a parameter of this node by name. Functions: %1.")
                                     .arg(expr::Program::functionNames().join(QStringLiteral(", "))));
                box->addWidgetRow(tr("Formula"), edit);
                connect(edit, &QLineEdit::editingFinished, this, [this, edit, key, mid] {
                    ParamRef r;
                    r.key = key;
                    const CompNode* n = shown(m_session, m_node);
                    const ParamModifier* mod = n ? modifiers::find(n->params, key, mid) : nullptr;
                    if (mod && mod->text == edit->text().trimmed())
                        return;
                    setParamExpression(r, ParamDescriptor {}, edit->text());
                });
            } else if (m.kind == ModifierKind::Connect) {
                const CompNode* t = m_session ? m_session->composition().node(m.targetNode) : nullptr;
                auto* text = new QLabel(t ? t->name + QStringLiteral(" > ") + complinks::paramLabel(*t, m.targetKey)
                                          : tr("(missing)"));
                text->setObjectName(QStringLiteral("CompModifierTarget:") + mid);
                text->setToolTip(tr("The parameter this value follows"));
                box->addWidgetRow(tr("Connected To"), text);
            }
            for (const modifiers::Control& c : modifiers::controls(m.kind)) {
                ParamDescriptor d;
                d.key = modifiers::controlKey(m.id, c.name);
                d.label = c.label;
                d.min = c.min;
                d.max = c.max;
                d.def = c.def;
                d.step = c.step;
                d.unit = c.unit;
                if (!c.choices.isEmpty()) {
                    d.type = ParamType::Choice;
                    d.choices = c.choices;
                    d.choiceLabels = c.choiceLabels;
                    d.defStatic = c.defChoice;
                } else {
                    d.type = c.isInt ? ParamType::Int : ParamType::Double;
                }
                ParamRef ref;
                ref.clipId = kProxyClipId;
                ref.scope = ParamScope::Effect;
                ref.effectId = node.id;
                ref.key = d.key;
                if (ParamRow* row = box->addParam(ref, d, *this)) {
                    for (QWidget* w : row->vimWidgets())
                        w->setToolTip(c.tooltip);
                }
            }
            layout->addWidget(box);
            m_modifierBoxes.append(box);
        }
    }
}

void CompInspector::buildGroupSection(QVBoxLayout* layout, const CompNode& node)
{
    const bool group = compgroups::isGroup(node);
    if (!group && node.instanceOf == 0)
        return;
    auto* box = new ParamGroupBox(group ? (node.macro ? tr("Macro") : tr("Group")) : tr("Instance"));
    box->setObjectName(QStringLiteral("CompGroupSection"));
    m_groupSection = box;
    const quint64 id = node.id;
    const Composition& comp = m_session->composition();
    if (group) {
        const int count = compgroups::members(comp, id, true).size();
        auto* text = new QLabel(tr("%1 node(s) inside").arg(count));
        text->setObjectName(QStringLiteral("CompGroupMembers"));
        text->setToolTip(tr("The nodes in this group. Select the group and use Collapse Group or double-click to show or hide them."));
        box->addWidgetRow(tr("Members"), text);
        auto* row = new QWidget;
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        auto* make = new QPushButton(node.macro ? tr("Edit Controls...") : tr("Make Macro..."));
        make->setObjectName(QStringLiteral("CompMakeMacro"));
        make->setToolTip(tr("Chooses which parameters of the nodes inside the group the macro shows as controls"));
        h->addWidget(make);
        auto* save = new QPushButton(tr("Save as Title..."));
        save->setObjectName(QStringLiteral("CompSaveMacro"));
        save->setToolTip(tr("Saves the group as a title in the Effects Library"));
        h->addWidget(save);
        auto* un = new QPushButton(tr("Ungroup"));
        un->setObjectName(QStringLiteral("CompUngroup"));
        un->setToolTip(tr("Takes the nodes out of the group"));
        h->addWidget(un);
        box->addWidgetRow(QString(), row);
        connect(make, &QPushButton::clicked, this, [this, id] { emit makeMacroRequested(id); });
        connect(save, &QPushButton::clicked, this, [this, id] { emit saveMacroRequested(id); });
        connect(un, &QPushButton::clicked, this, [this, id] {
            m_session->setSelection({id}, {}, id);
            m_session->ungroupSelection();
        });
        if (node.macro) {
            // Remove a control: one button per control.
            for (const MacroControl& c : node.controls) {
                auto* remove = new QToolButton;
                remove->setObjectName(QStringLiteral("CompRemoveControl:") + c.key);
                remove->setText(tr("Remove"));
                remove->setToolTip(tr("Takes this control off the macro; the parameter inside keeps its value"));
                box->addWidgetRow(c.label, remove);
                connect(remove, &QToolButton::clicked, this,
                    [this, id, key = c.key] { m_session->removeMacroControl(id, key); });
            }
        }
    } else {
        const CompNode* original = comp.node(node.instanceOf);
        auto* text = new QLabel(original ? tr("Settings of %1").arg(original->name) : tr("(the original is missing)"));
        text->setObjectName(QStringLiteral("CompInstanceOf"));
        text->setToolTip(tr("This node shows the settings of its original: change them there"));
        box->addWidgetRow(tr("Instance of"), text);
        auto* indep = new QPushButton(tr("Make Independent"));
        indep->setObjectName(QStringLiteral("CompMakeIndependent"));
        indep->setToolTip(tr("Cuts the instance loose: it keeps a copy of the settings and has its own from now on"));
        box->addWidgetRow(QString(), indep);
        connect(indep, &QPushButton::clicked, this, [this, id] { m_session->makeIndependent(id); });
    }
    layout->addWidget(box);
}

} // namespace kk
