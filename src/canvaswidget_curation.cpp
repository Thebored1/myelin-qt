#include "canvaswidget.h"

#include "canvascuration.h"
#include "historystore.h"
#include "theme.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUuid>

#include <algorithm>

namespace {
QString newId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QRectF boundsOf(const QVector<CanvasObject> &objects)
{
    QRectF bounds;
    bool any = false;
    for (const CanvasObject &object : objects) {
        const QRectF b = object.worldBounds();
        if (b.width() <= 0 || b.height() <= 0) continue;
        bounds = any ? bounds.united(b) : b;
        any = true;
    }
    return bounds;
}
} // namespace

void CanvasWidget::setCanvasStore(CanvasStore *store)
{
    m_canvasStore = store;
}

QString CanvasWidget::selectionGroupId() const
{
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) return {};
    const QString primary = m_canvas.objects.at(selected.first()).id;
    QString groupId = groupIdForObject(primary);
    if (groupId.isEmpty()) return {};
    for (int index : selected) {
        if (groupIdForObject(m_canvas.objects.at(index).id) != groupId) return {};
    }
    return groupId;
}

bool CanvasWidget::captureStage(const QString &name, const QString &role,
                                const QString &decision, bool showInProcess,
                                const QByteArray &snapshotBytes, QString *error)
{
    if (!m_canvasStore || m_canvas.id.isEmpty()) {
        if (error) *error = tr("The canvas has no local store.");
        return false;
    }
    const QByteArray bytes = snapshotBytes.isEmpty()
        ? CanvasCuration::stageSnapshotBytes(m_canvas)
        : CanvasCuration::normalizeStageSnapshotBytes(snapshotBytes, error);
    if (bytes.isEmpty()) return false;
    const QString hash = m_canvasStore->writeCuratedSnapshot(m_canvas.id, bytes, error);
    if (hash.isEmpty()) return false;
    pushUndoSnapshot(QStringLiteral("Capture stage"));
    CanvasStage stage;
    stage.id = newId();
    stage.name = name.trimmed().isEmpty()
        ? tr("Stage %1").arg(m_canvas.stages.size() + 1) : name.trimmed();
    stage.role = (role == QLatin1String("draft") || role == QLatin1String("final"))
        ? role : QStringLiteral("process");
    stage.decision = decision.trimmed();
    stage.snapshot = hash;
    stage.showInProcess = showInProcess;
    int maxOrder = -1;
    for (const CanvasStage &existing : std::as_const(m_canvas.stages)) {
        maxOrder = qMax(maxOrder, existing.order);
    }
    stage.order = maxOrder + 1;
    stage.created = stage.modified = QDateTime::currentDateTime();
    m_canvas.stages.append(stage);
    emit edited();
    emit statusMessage(tr("Pinned stage “%1”").arg(stage.displayName()));
    update();
    return true;
}

bool CanvasWidget::updateStage(const CanvasStage &stage)
{
    for (int i = 0; i < m_canvas.stages.size(); ++i) {
        if (m_canvas.stages.at(i).id != stage.id) continue;
        pushUndoSnapshot(QStringLiteral("Edit stage"));
        CanvasStage next = m_canvas.stages.at(i);
        next.name = stage.name.trimmed().isEmpty() ? next.name : stage.name.trimmed();
        next.role = (stage.role == QLatin1String("draft") || stage.role == QLatin1String("final"))
            ? stage.role : QStringLiteral("process");
        next.decision = stage.decision;
        next.showInProcess = stage.showInProcess;
        next.modified = QDateTime::currentDateTime();
        m_canvas.stages[i] = next;
        emit edited();
        update();
        return true;
    }
    return false;
}

bool CanvasWidget::removeStage(const QString &id)
{
    for (int i = 0; i < m_canvas.stages.size(); ++i) {
        if (m_canvas.stages.at(i).id != id) continue;
        pushUndoSnapshot(QStringLiteral("Delete stage"));
        m_canvas.stages.removeAt(i);
        for (int k = 0; k < m_canvas.stages.size(); ++k) m_canvas.stages[k].order = k;
        emit edited();
        update();
        return true;
    }
    return false;
}

bool CanvasWidget::moveStage(const QString &id, int delta)
{
    int index = -1;
    for (int i = 0; i < m_canvas.stages.size(); ++i) {
        if (m_canvas.stages.at(i).id == id) { index = i; break; }
    }
    if (index < 0) return false;
    const int target = qBound(0, index + delta, int(m_canvas.stages.size()) - 1);
    if (target == index) return false;
    pushUndoSnapshot(QStringLiteral("Reorder stages"));
    m_canvas.stages.move(index, target);
    for (int i = 0; i < m_canvas.stages.size(); ++i) m_canvas.stages[i].order = i;
    emit edited();
    update();
    return true;
}

bool CanvasWidget::retainSelectionAlternative(const QString &name, const QString &status,
                                              const QString &decision, bool showInProcess,
                                              QString *error)
{
    if (!m_canvasStore || m_canvas.id.isEmpty()) {
        if (error) *error = tr("The canvas has no local store.");
        return false;
    }
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) {
        if (error) *error = tr("Select the panel or objects to retain first.");
        return false;
    }
    CanvasWork temp = m_canvas;
    QString groupId = selectionGroupId();
    QSet<QString> selectedIds;
    for (int index : selected) selectedIds.insert(m_canvas.objects.at(index).id);
    if (groupId.isEmpty()) {
        // Make a panel group for the selection so the retained state has a
        // stable identity to compare against and promote back into.
        CanvasGroup group;
        group.id = newId();
        group.name = tr("Panel %1").arg(temp.groups.size() + 1);
        for (int index : selected) group.objectIds.append(m_canvas.objects.at(index).id);
        for (const CanvasLink &link : temp.links) {
            if (selectedIds.contains(link.fromId) && selectedIds.contains(link.toId)) {
                group.linkIds.append(link.id);
            }
        }
        for (int i = int(temp.groups.size()) - 1; i >= 0; --i) {
            CanvasGroup &existing = temp.groups[i];
            for (int k = int(existing.objectIds.size()) - 1; k >= 0; --k) {
                if (selectedIds.contains(existing.objectIds.at(k))) existing.objectIds.removeAt(k);
            }
            if (existing.objectIds.isEmpty()) temp.groups.removeAt(i);
        }
        temp.groups.append(group);
        groupId = group.id;
    }
    QRectF frame;
    const QByteArray bytes = CanvasCuration::alternativeSnapshotBytes(temp, groupId, &frame, error);
    if (bytes.isEmpty()) return false;
    const QString hash = m_canvasStore->writeCuratedSnapshot(m_canvas.id, bytes, error);
    if (hash.isEmpty()) return false;

    pushUndoSnapshot(QStringLiteral("Retain alternative"));
    m_canvas = temp;
    CanvasAlternative alt;
    alt.id = newId();
    alt.groupId = groupId;
    alt.name = name.trimmed().isEmpty()
        ? tr("Alternative %1").arg(m_canvas.alternatives.size() + 1) : name.trimmed();
    alt.status = (status == QLatin1String("exploration") || status == QLatin1String("candidate")
                  || status == QLatin1String("selected"))
        ? status : QStringLiteral("rejected");
    alt.decision = decision.trimmed();
    alt.snapshot = hash;
    alt.frame = frame;
    alt.showInProcess = showInProcess;
    int maxOrder = -1;
    for (const CanvasAlternative &existing : std::as_const(m_canvas.alternatives)) {
        maxOrder = qMax(maxOrder, existing.order);
    }
    alt.order = maxOrder + 1;
    alt.created = alt.modified = QDateTime::currentDateTime();
    m_canvas.alternatives.append(alt);
    rebuildSpatialIndex();
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    emit statusMessage(tr("Retained alternative “%1”").arg(alt.displayName()));
    update();
    return true;
}

bool CanvasWidget::updateAlternative(const CanvasAlternative &alternative)
{
    for (int i = 0; i < m_canvas.alternatives.size(); ++i) {
        if (m_canvas.alternatives.at(i).id != alternative.id) continue;
        pushUndoSnapshot(QStringLiteral("Edit alternative"));
        CanvasAlternative next = m_canvas.alternatives.at(i);
        next.name = alternative.name.trimmed().isEmpty() ? next.name : alternative.name.trimmed();
        if (alternative.status == QLatin1String("rejected")
            || alternative.status == QLatin1String("exploration")
            || alternative.status == QLatin1String("candidate")
            || alternative.status == QLatin1String("selected")) {
            next.status = alternative.status;
        }
        next.decision = alternative.decision;
        next.showInProcess = alternative.showInProcess;
        next.modified = QDateTime::currentDateTime();
        m_canvas.alternatives[i] = next;
        emit edited();
        update();
        return true;
    }
    return false;
}

bool CanvasWidget::removeAlternative(const QString &id)
{
    for (int i = 0; i < m_canvas.alternatives.size(); ++i) {
        if (m_canvas.alternatives.at(i).id != id) continue;
        pushUndoSnapshot(QStringLiteral("Delete alternative"));
        m_canvas.alternatives.removeAt(i);
        for (int k = 0; k < m_canvas.alternatives.size(); ++k) m_canvas.alternatives[k].order = k;
        emit edited();
        update();
        return true;
    }
    return false;
}

bool CanvasWidget::promoteAlternative(const QString &id, QString *error)
{
    if (!m_canvasStore || m_canvas.id.isEmpty()) {
        if (error) *error = tr("The canvas has no local store.");
        return false;
    }
    int altIndex = -1;
    for (int i = 0; i < m_canvas.alternatives.size(); ++i) {
        if (m_canvas.alternatives.at(i).id == id) { altIndex = i; break; }
    }
    if (altIndex < 0) {
        if (error) *error = tr("That alternative no longer exists.");
        return false;
    }
    const CanvasAlternative alt = m_canvas.alternatives.at(altIndex);
    int groupIndex = -1;
    for (int i = 0; i < m_canvas.groups.size(); ++i) {
        if (m_canvas.groups.at(i).id == alt.groupId) { groupIndex = i; break; }
    }
    if (groupIndex < 0) {
        if (error) *error = tr("The group this alternative belongs to no longer exists.");
        return false;
    }
    const QByteArray raw = m_canvasStore->readCuratedSnapshot(m_canvas.id, alt.snapshot, error);
    if (raw.isEmpty()) return false;
    CanvasCuration::AlternativePayload payload;
    if (!CanvasCuration::parseAlternativeSnapshot(raw, &payload, error)) return false;
    QStringList sourceProblems;
    if (!CanvasCuration::verifyPayloadSources(payload, &sourceProblems)) {
        if (error) *error = sourceProblems.join(QStringLiteral("; "));
        return false;
    }

    const CanvasGroup liveGroup = m_canvas.groups.at(groupIndex);
    QSet<QString> oldGroupIds;
    QVector<CanvasObject> oldGroupObjects;
    for (const CanvasObject &object : m_canvas.objects) {
        if (liveGroup.objectIds.contains(object.id)) {
            oldGroupIds.insert(object.id);
            oldGroupObjects.append(object);
        }
    }
    const QRectF oldBounds = boundsOf(oldGroupObjects);
    const QPointF origin = oldBounds.isNull() ? QPointF(0, 0) : oldBounds.topLeft();

    // Remap IDs only if a retained object/link ID collides with a live
    // object/link outside this group.
    QSet<QString> otherObjectIds;
    for (const CanvasObject &object : m_canvas.objects) {
        if (!oldGroupIds.contains(object.id)) otherObjectIds.insert(object.id);
    }
    QHash<QString, QString> objectIdMap;
    for (const CanvasObject &object : payload.objects) {
        if (otherObjectIds.contains(object.id) || objectIdMap.values().contains(object.id)) {
            objectIdMap.insert(object.id, newId());
        }
    }
    QSet<QString> oldGroupLinkIds;
    for (const CanvasLink &link : m_canvas.links) {
        if (liveGroup.linkIds.contains(link.id)
            || (oldGroupIds.contains(link.fromId) && oldGroupIds.contains(link.toId))) {
            oldGroupLinkIds.insert(link.id);
        }
    }
    QSet<QString> otherLinkIds;
    for (const CanvasLink &link : m_canvas.links) {
        if (!oldGroupLinkIds.contains(link.id)) otherLinkIds.insert(link.id);
    }
    QHash<QString, QString> linkIdMap;
    for (const CanvasLink &link : payload.links) {
        if (otherLinkIds.contains(link.id) || linkIdMap.values().contains(link.id)) {
            linkIdMap.insert(link.id, newId());
        }
    }

    QVector<CanvasObject> promotedObjects;
    for (CanvasObject object : payload.objects) {
        if (objectIdMap.contains(object.id)) object.id = objectIdMap.value(object.id);
        object.x += origin.x();
        object.y += origin.y();
        clampObjectToSheet(object);
        promotedObjects.append(object);
    }
    QVector<CanvasLink> promotedLinks;
    for (CanvasLink link : payload.links) {
        if (linkIdMap.contains(link.id)) link.id = linkIdMap.value(link.id);
        if (objectIdMap.contains(link.fromId)) link.fromId = objectIdMap.value(link.fromId);
        if (objectIdMap.contains(link.toId)) link.toId = objectIdMap.value(link.toId);
        promotedLinks.append(link);
    }
    CanvasGroup promotedGroup = liveGroup;
    promotedGroup.objectIds.clear();
    for (const CanvasObject &object : promotedObjects) promotedGroup.objectIds.append(object.id);
    promotedGroup.linkIds.clear();
    for (const CanvasLink &link : promotedLinks) promotedGroup.linkIds.append(link.id);

    pushUndoSnapshot(QStringLiteral("Promote alternative"));
    // Remove the old live group construction and its links.
    for (int i = int(m_canvas.objects.size()) - 1; i >= 0; --i) {
        if (oldGroupIds.contains(m_canvas.objects.at(i).id)) {
            m_textCaches.remove(m_canvas.objects.at(i).id);
            m_visualCache.remove(m_canvas.objects.at(i).id);
            m_canvas.objects.removeAt(i);
        }
    }
    for (int i = int(m_canvas.links.size()) - 1; i >= 0; --i) {
        if (oldGroupLinkIds.contains(m_canvas.links.at(i).id)) m_canvas.links.removeAt(i);
    }
    m_canvas.groups.removeAt(groupIndex);
    m_canvas.alternatives.removeAt(altIndex);
    for (int i = 0; i < m_canvas.alternatives.size(); ++i) m_canvas.alternatives[i].order = i;

    for (const CanvasObject &object : promotedObjects) {
        m_canvas.objects.append(object);
        if (!object.sourcePath.isEmpty()) {
            if (!m_canvas.sources.contains(object.sourcePath)) {
                m_canvas.sources.append(object.sourcePath);
            }
            if (object.sourceSha256.size() == 32
                && !m_canvas.sourceHashes.contains(object.sourcePath)) {
                m_canvas.sourceHashes.insert(object.sourcePath, object.sourceSha256);
            }
        }
    }
    for (const CanvasLink &link : promotedLinks) m_canvas.links.append(link);
    m_canvas.groups.append(promotedGroup);

    m_focusedLinkObject.clear();
    rebuildSpatialIndex();
    recomputeContentHeight();
    selectObjects(promotedGroup.objectIds);
    emit edited();
    emit statusMessage(tr("Promoted “%1” to selected").arg(alt.displayName()));
    update();
    return true;
}
