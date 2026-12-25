#pragma once

#include "ui/NoteListDrag.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace pin_notes::test_platform {

// Reference vector-based reorder target oracle retained for test parity against
// ui::compute_uniform_note_reorder_target and non-uniform row-top math checks.
inline ui::NoteReorderTarget compute_note_reorder_target(
    int pointer_y_px,
    const std::vector<int>& section_row_tops_px,
    int row_height_px,
    std::size_t source_index) noexcept {
    const std::size_t count = section_row_tops_px.size();
    if (count <= 1u || row_height_px <= 0 || source_index >= count) {
        return ui::NoteReorderTarget{source_index < count ? source_index : 0u, 0, true};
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
    return ui::NoteReorderTarget{target_idx, indicator_y, is_no_op};
}

}  // namespace pin_notes::test_platform
