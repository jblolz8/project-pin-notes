#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

namespace pin_notes::ui {

struct NoteReorderTarget {
    std::size_t target_index_within_kind = 0;
    int indicator_y_px = 0;
    bool is_no_op = true;
};

// Returns true once pointer movement reaches or exceeds the drag threshold (enforcing >= 4px).
inline bool exceeds_drag_threshold(int start_x,
                                   int start_y,
                                   int cur_x,
                                   int cur_y,
                                   int cx_drag,
                                   int cy_drag) noexcept {
    const int min_dx = (std::max)(4, cx_drag);
    const int min_dy = (std::max)(4, cy_drag);
    const std::int64_t dx =
        std::llabs(static_cast<std::int64_t>(cur_x) - static_cast<std::int64_t>(start_x));
    const std::int64_t dy =
        std::llabs(static_cast<std::int64_t>(cur_y) - static_cast<std::int64_t>(start_y));
    return dx >= static_cast<std::int64_t>(min_dx) || dy >= static_cast<std::int64_t>(min_dy);
}

// Computes the clamped insertion target within a single note section (Temporary or Opened).
inline NoteReorderTarget compute_note_reorder_target(
    int pointer_y_px,
    const std::vector<int>& section_row_tops_px,
    int row_height_px,
    std::size_t source_index) noexcept {
    const std::size_t count = section_row_tops_px.size();
    if (count <= 1u || row_height_px <= 0 || source_index >= count) {
        return NoteReorderTarget{source_index < count ? source_index : 0u, 0, true};
    }

    const std::int64_t py = static_cast<std::int64_t>(pointer_y_px);
    const std::int64_t half_h = static_cast<std::int64_t>(row_height_px) / 2;
    std::size_t slot = count;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t mid = static_cast<std::int64_t>(section_row_tops_px[i]) + half_h;
        if (py < mid) {
            slot = i;
            break;
        }
    }

    int indicator_y = 0;
    if (slot < count) {
        indicator_y = section_row_tops_px[slot];
    } else {
        const std::int64_t end_y = static_cast<std::int64_t>(section_row_tops_px.back()) +
                                   static_cast<std::int64_t>(row_height_px);
        indicator_y = static_cast<int>(std::clamp<std::int64_t>(
            end_y, static_cast<std::int64_t>((std::numeric_limits<int>::min)()),
            static_cast<std::int64_t>((std::numeric_limits<int>::max)())));
    }

    const bool is_no_op = (slot == source_index || slot == source_index + 1u);
    const std::size_t target_idx =
        is_no_op ? source_index : ((slot > source_index) ? (slot - 1u) : slot);
    return NoteReorderTarget{target_idx, indicator_y, is_no_op};
}

// Zero-allocation O(1) overload for uniform arithmetic row grids (start_y + i * row_height_px).
inline NoteReorderTarget compute_uniform_note_reorder_target(
    int pointer_y_px,
    int section_start_y_px,
    std::size_t row_count,
    int row_height_px,
    std::size_t source_index) noexcept {
    if (row_count <= 1u || row_height_px <= 0 || source_index >= row_count) {
        return NoteReorderTarget{source_index < row_count ? source_index : 0u, 0, true};
    }

    const std::int64_t py = static_cast<std::int64_t>(pointer_y_px);
    const std::int64_t start_y = static_cast<std::int64_t>(section_start_y_px);
    const std::int64_t rh = static_cast<std::int64_t>(row_height_px);
    const std::int64_t first_mid = start_y + rh / 2;

    std::size_t slot = 0u;
    if (py >= first_mid) {
        const std::int64_t delta = py - first_mid;
        const std::uint64_t raw_slot = static_cast<std::uint64_t>(delta / rh) + 1u;
        slot = (raw_slot >= static_cast<std::uint64_t>(row_count))
                   ? row_count
                   : static_cast<std::size_t>(raw_slot);
    }

    const std::int64_t max_i64 = (std::numeric_limits<std::int64_t>::max)();
    const std::uint64_t slot_u64 = static_cast<std::uint64_t>(slot);
    const std::uint64_t max_mult = static_cast<std::uint64_t>(max_i64 / rh);
    std::int64_t raw_y = max_i64;
    if (slot_u64 <= max_mult) {
        const std::int64_t offset = static_cast<std::int64_t>(slot_u64) * rh;
        raw_y = (start_y > max_i64 - offset) ? max_i64 : (start_y + offset);
    }
    const int indicator_y = static_cast<int>(std::clamp<std::int64_t>(
        raw_y, static_cast<std::int64_t>((std::numeric_limits<int>::min)()),
        static_cast<std::int64_t>((std::numeric_limits<int>::max)())));

    const bool is_no_op = (slot == source_index || slot == source_index + 1u);
    const std::size_t target_idx =
        is_no_op ? source_index : ((slot > source_index) ? (slot - 1u) : slot);
    return NoteReorderTarget{target_idx, indicator_y, is_no_op};
}

}  // namespace pin_notes::ui
