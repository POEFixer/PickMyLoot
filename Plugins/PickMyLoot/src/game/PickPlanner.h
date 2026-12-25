// PickPlanner.h - which ground item the pickup tick clicks next. No host calls (the
// caller hands in the projection), so the tests run it alone.
//
// The nearest wanted item goes first. But a click on an item out of reach makes the
// character WALK to it, and a click on another item meanwhile turns it round:
// "always the nearest" sends it back and forth between two far items until both have
// used up their attempts. So while the walk to the clicked item (the goal) makes
// progress, a far item is clicked only when it lies the same way. A click the same
// way, the goal itself included, costs no attempt: the character cannot be there yet.
// The goal is clicked again every kSameItemRetryMs on the way: it also comes closer
// when the player steers past it by hand, and a click from afar may be lost then.
#pragma once

#include "../common/GameGates.h"
#include "LootTypes.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace PickMyLoot {

class PickPlanner {
public:
    // An item that is still there after this many clicks cannot be picked
    // (inventory full, label hidden by the loot filter, out of reach): it is
    // skipped until the area changes or picking is restarted.
    static constexpr int kMaxAttemptsPerItem = 4;
    static constexpr uint64_t kSameItemRetryMs = 500;

    // An item closer than this needs no walk worth following.
    static constexpr float kNearCells = 12.0f;
    // An item lies the same way as the goal when it is this close to it, or when the
    // character sees both within 45 degrees.
    static constexpr float kBesideCells = 8.0f;
    static constexpr float kSameWayCosine = 0.7f;
    // The walk makes progress while the goal comes a cell closer within kWalkStallMs.
    static constexpr float kWalkStepCells = 1.0f;
    static constexpr uint64_t kWalkStallMs = 400;
    // A player who steers by hand towards the goal is not waited for longer than this.
    static constexpr uint64_t kWalkMaxMs = 3000;

    struct Choice {
        const GroundItem* item = nullptr;  // points into `items`
        float screenX = 0.f, screenY = 0.f;
        int wantedVisible = 0;             // wanted items on screen, skipped ones left out
        bool sameWay = false;              // the item lies on the way the character walks
        bool walking = false;              // no item now, because the character is on its way to one
    };

    // items: one worker frame, nearest first, taken at frameMs (the clock of
    // nowMs). project(item, x&, y&) -> bool: where the item is on the screen now.
    template <class Project>
    Choice Choose(const std::vector<GroundItem>& items, uint64_t frameMs, uint64_t nowMs, Project&& project) {
        const GroundItem* goal = FollowWalk(items, frameMs, nowMs);
        Choice c;
        for (const GroundItem& g : items) {
            if (!g.onScreen || !g.wanted || Skipped(g.id)) continue;
            ++c.wantedVisible;
            if (c.item) continue;
            const bool sameWay = goal && SameWay(g, *goal);
            if (goal && !sameWay && g.distance > kNearCells) continue;
            if (g.id == m_lastClickedId && nowMs - m_lastClickedAt < kSameItemRetryMs) continue;
            float x = 0.f, y = 0.f;
            if (!project(g, x, y)) continue;
            c.item = &g;
            c.screenX = x;
            c.screenY = y;
            c.sameWay = sameWay;
        }
        c.walking = goal && !c.item;
        return c;
    }

    // `choice` is this tick's, with an item: the frame it points into must still live.
    void OnClicked(const Choice& choice, uint64_t nowMs) {
        const GroundItem& g = *choice.item;
        m_lastClickedId = g.id;
        m_lastClickedAt = nowMs;
        if (choice.sameWay) return;  // the walk goes on
        if (++m_attempts[g.id] >= kMaxAttemptsPerItem) m_skipped.insert(g.id);
        if (m_walking || g.distance <= kNearCells) return;
        m_walking = true;
        m_goalId = g.id;
        m_goalBest = g.distance;
        m_walkStartedAt = nowMs;
        m_walkProgressAt = nowMs;  // the click opens the window: the game needs a moment to react
    }

    bool Skipped(uint32_t id) const { return m_skipped.count(id) != 0; }
    size_t SkippedCount() const { return m_skipped.size(); }

    // Item ids belong to one area: forget them on an area change too.
    void Reset() { *this = PickPlanner{}; }

private:
    static bool SameWay(const GroundItem& a, const GroundItem& b) {
        const float dx = (a.worldX - b.worldX) / PfGates::kGridToWorld;
        const float dy = (a.worldY - b.worldY) / PfGates::kGridToWorld;
        const float apart2 = dx * dx + dy * dy;
        if (apart2 <= kBesideCells * kBesideCells) return true;
        // The angle at the character, from the three distances (law of cosines).
        const float product = 2.0f * a.distance * b.distance;
        return a.distance * a.distance + b.distance * b.distance - apart2 >= kSameWayCosine * product;
    }

    // The item the character walks to, or nullptr once that walk is over: the item
    // is gone or no longer wanted, comes no closer, or the walk took too long.
    const GroundItem* FollowWalk(const std::vector<GroundItem>& items, uint64_t frameMs, uint64_t nowMs) {
        if (!m_walking) return nullptr;
        const GroundItem* goal = nullptr;
        for (const GroundItem& g : items) {
            if (g.id != m_goalId) continue;
            if (g.wanted) goal = &g;
            break;
        }
        // Progress is measured on the frames' own clock: a frame from before the
        // click says nothing about the walk.
        if (goal && frameMs > m_walkStartedAt && goal->distance <= m_goalBest - kWalkStepCells) {
            m_goalBest = goal->distance;
            m_walkProgressAt = frameMs;
        }
        const bool stalled = frameMs > m_walkProgressAt && frameMs - m_walkProgressAt >= kWalkStallMs;
        if (!goal || stalled || nowMs - m_walkStartedAt >= kWalkMaxMs) {
            m_walking = false;
            return nullptr;
        }
        return goal;
    }

    std::unordered_map<uint32_t, int> m_attempts;
    std::unordered_set<uint32_t> m_skipped;
    uint32_t m_lastClickedId = 0;
    uint64_t m_lastClickedAt = 0;

    bool m_walking = false;
    uint32_t m_goalId = 0;
    float m_goalBest = 0.f;  // the closest the goal has been since the click, in cells
    uint64_t m_walkStartedAt = 0;
    uint64_t m_walkProgressAt = 0;
};

}  // namespace PickMyLoot
