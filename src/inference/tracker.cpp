/**
 * @file tracker.cpp
 * @brief 简易 IoU 多目标跟踪器
 *
 * 每帧用贪心 IoU 匹配检测框与已有 track。
 * 连续 N 帧未匹配则删除，连续 M 帧匹配则确认。
 */

#include "inference/tracker.h"
#include <algorithm>
#include <cmath>

namespace lpd {

Tracker::Tracker() : config_{} {}
Tracker::Tracker(const Config& cfg) : config_(cfg) {}

void Tracker::reset() {
    tracked_.clear();
    next_id_ = 1;
}

std::vector<Track> Tracker::update(const std::vector<Track>& detections) {
    // 1. 基于 IoU 的贪心匹配
    const int n = static_cast<int>(tracked_.size());
    const int m = static_cast<int>(detections.size());

    std::vector<bool> matched_det(m, false);
    std::vector<int> match_for_track(n, -1);  // track → detection index

    for (int t = 0; t < n; ++t) {
        float best_iou = config_.iou_threshold;
        int best_j = -1;
        for (int j = 0; j < m; ++j) {
            if (matched_det[j]) continue;
            float iou = calcIoU(tracked_[t], TrackInternal{
                .x1 = detections[j].x1, .y1 = detections[j].y1,
                .x2 = detections[j].x2, .y2 = detections[j].y2});
            if (iou > best_iou) {
                best_iou = iou;
                best_j = j;
            }
        }
        if (best_j >= 0) {
            match_for_track[t] = best_j;
            matched_det[best_j] = true;
        }
    }

    // 2. 更新匹配到的 track
    for (int t = 0; t < n; ++t) {
        if (match_for_track[t] >= 0) {
            int j = match_for_track[t];
            tracked_[t].x1 = detections[j].x1;
            tracked_[t].y1 = detections[j].y1;
            tracked_[t].x2 = detections[j].x2;
            tracked_[t].y2 = detections[j].y2;
            tracked_[t].confidence = detections[j].confidence;
            tracked_[t].age++;
            tracked_[t].hits++;
        } else {
            tracked_[t].age--;
        }
    }

    // 3. 为未匹配的检测创建新 track
    for (int j = 0; j < m; ++j) {
        if (!matched_det[j]) {
        TrackInternal nt;
            nt.id  = next_id_++;
            nt.age = 1;
            nt.hits = 1;
            nt.x1 = detections[j].x1;
            nt.y1 = detections[j].y1;
            nt.x2 = detections[j].x2;
            nt.y2 = detections[j].y2;
            nt.confidence = detections[j].confidence;
            tracked_.push_back(nt);
        }
    }

    // 4. 删除超时 track
    tracked_.erase(
        std::remove_if(tracked_.begin(), tracked_.end(),
            [this](const TrackInternal& t) { return t.age <= 0; }),
        tracked_.end());

    // 5. 输出已确认的 track
    std::vector<Track> result;
    for (const auto& t : tracked_) {
        if (t.hits >= config_.min_hits) {
            Track tr;
            tr.track_id   = t.id;
            tr.x1         = t.x1;
            tr.y1         = t.y1;
            tr.x2         = t.x2;
            tr.y2         = t.y2;
            tr.confidence = t.confidence;
            result.push_back(tr);
        }
    }
    return result;
}

float Tracker::calcIoU(const TrackInternal& a, const TrackInternal& b) {
    float ix1 = std::max(a.x1, b.x1);
    float iy1 = std::max(a.y1, b.y1);
    float ix2 = std::min(a.x2, b.x2);
    float iy2 = std::min(a.y2, b.y2);

    float iw = std::max(0.0f, ix2 - ix1);
    float ih = std::max(0.0f, iy2 - iy1);
    float inter = iw * ih;

    float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
    float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
    float uni = area_a + area_b - inter;

    return (uni > 1e-6f) ? inter / uni : 0.0f;
}

int Tracker::activeCount() const {
    int count = 0;
    for (const auto& t : tracked_)
        if (t.hits >= config_.min_hits) count++;
    return count;
}

} // namespace lpd
