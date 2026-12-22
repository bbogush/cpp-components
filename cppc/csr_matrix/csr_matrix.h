/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#ifndef CPPC_CSR_MATRIX_H
#define CPPC_CSR_MATRIX_H

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace cppc::csr_matrix {

// A sparse matrix in compressed sparse row form, for data that is built rarely and read often. It
// stores only the cells that have a value. The cells of all rows are in one array, sorted by row
// and then by column, and for each row the matrix keeps the position where its cells start. Reading
// a row is two adjacent reads and never allocates. An empty row costs 4 bytes.
//
// The matrix is not synchronized. Any number of threads may read it while none builds it.
//
// Value cannot be bool, because std::vector<bool> does not store contiguous values.
template<typename Value>
    requires std::movable<Value> && (!std::same_as<Value, bool>)
class CsrMatrix {
public:
    // One cell, in coordinate form.
    struct Entry {
        size_t row;
        size_t column;
        Value value;
    };

    // The cells of one row, in column order. columns[i] is the column of values[i].
    struct RowView {
        std::span<const Value> values;
        std::span<const uint32_t> columns;

        size_t size() const noexcept
        {
            return values.size();
        }

        bool empty() const noexcept
        {
            return values.empty();
        }
    };

    // Has no rows and no columns until build() succeeds. A moved-from matrix has no rows.
    CsrMatrix() = default;

    // Replaces the contents and the size. Entries may come in any order. Returns
    // std::errc::invalid_argument for a row or column out of range, or for two entries in the same
    // cell. Returns std::errc::value_too_large for a column count or a number of entries above
    // what 32 bits can count, and for a row count from that limit up, because the row starts take
    // one more element. The matrix is unchanged on error.
    std::error_code build(size_t row_count, size_t column_count, std::vector<Entry> entries)
    {
        constexpr size_t max_32 = std::numeric_limits<uint32_t>::max();
        // With a 32-bit size_t, row_count + 1 would wrap for a row count of max_32.
        if (row_count >= max_32 || column_count > max_32 || entries.size() > max_32) {
            return std::make_error_code(std::errc::value_too_large);
        }
        const auto out_of_range = [row_count, column_count](const Entry &entry) {
            return entry.row >= row_count || entry.column >= column_count;
        };
        if (std::ranges::any_of(entries, out_of_range)) {
            return std::make_error_code(std::errc::invalid_argument);
        }

        std::ranges::sort(entries, {},
            [](const Entry &entry) { return std::pair(entry.row, entry.column); });
        const auto same_cell = [](const Entry &left, const Entry &right) {
            return left.row == right.row && left.column == right.column;
        };
        if (std::ranges::adjacent_find(entries, same_cell) != entries.end()) {
            return std::make_error_code(std::errc::invalid_argument);
        }

        // Counts the cells of row i at i + 1, so that the running sum gives each row's start.
        std::vector<uint32_t> new_row_starts(row_count + 1, 0);
        std::vector<Value> new_values;
        std::vector<uint32_t> new_columns;
        new_values.reserve(entries.size());
        new_columns.reserve(entries.size());
        for (auto &entry : entries) {
            ++new_row_starts[entry.row + 1];
            new_values.push_back(std::move(entry.value));
            new_columns.push_back(static_cast<uint32_t>(entry.column));
        }
        std::partial_sum(new_row_starts.begin(), new_row_starts.end(), new_row_starts.begin());

        column_limit = column_count;
        row_starts = std::move(new_row_starts);
        values = std::move(new_values);
        columns = std::move(new_columns);
        return {};
    }

    // index must be less than row_count(). Unchecked. Valid until the next build() that succeeds.
    RowView row(size_t index) const noexcept
    {
        const size_t start = row_starts[index];
        const size_t size = row_starts[index + 1] - start;
        return {
            { values.data() + start,  size },
            { columns.data() + start, size }
        };
    }

    size_t row_count() const noexcept
    {
        // Empty only before the first build() and after a move.
        return row_starts.empty() ? 0 : row_starts.size() - 1;
    }

    size_t column_count() const noexcept
    {
        return column_limit;
    }

    // Cells that have a value, in all rows.
    size_t value_count() const noexcept
    {
        return values.size();
    }

private:
    size_t column_limit = 0;
    // The cells of row i are [row_starts[i], row_starts[i + 1]).
    std::vector<uint32_t> row_starts;
    std::vector<Value> values;
    // The column of each value.
    std::vector<uint32_t> columns;
};

} // namespace cppc::csr_matrix

#endif // CPPC_CSR_MATRIX_H
