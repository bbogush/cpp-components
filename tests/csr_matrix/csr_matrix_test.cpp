/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/csr_matrix/csr_matrix.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using cppc::csr_matrix::CsrMatrix;
using IntMatrix = CsrMatrix<int>;
using Entries = std::vector<IntMatrix::Entry>;
using Cells = std::vector<std::pair<uint32_t, int>>;

template<typename Value>
std::vector<Value> to_vector(std::span<const Value> values)
{
    return { values.begin(), values.end() };
}

// The row as (column, value) pairs.
Cells cells(const IntMatrix &matrix, size_t row)
{
    const auto view = matrix.row(row);
    Cells result;
    for (size_t i = 0; i < view.size(); ++i) {
        result.emplace_back(view.columns[i], view.values[i]);
    }
    return result;
}

struct NoDefault {
    explicit NoDefault(int number) : number(number)
    {
    }

    int number;
};

// Its private element type is incomplete as a default constructible type until the class ends, so
// it does not compile if CsrMatrix asks for a default constructor.
class NestedElementOwner {
public:
    std::error_code build(int number)
    {
        const std::vector<Matrix::Entry> entries {
            { 0, 0, { number } }
        };
        return matrix.build(1, 1, entries);
    }

    int first() const
    {
        return matrix.row(0).values[0].number;
    }

private:
    struct Element {
        int number = 0;
    };

    using Matrix = CsrMatrix<Element>;

    Matrix matrix;
};

template<typename Value>
concept Storable = requires { typename CsrMatrix<Value>; };

} // namespace

TEST(CsrMatrixTest, HasNoRowsAtFirst)
{
    const IntMatrix matrix;

    EXPECT_EQ(matrix.row_count(), 0U);
    EXPECT_EQ(matrix.column_count(), 0U);
    EXPECT_EQ(matrix.value_count(), 0U);
}

TEST(CsrMatrixTest, BuildWithoutEntriesGivesEmptyCells)
{
    IntMatrix matrix;

    ASSERT_FALSE(matrix.build(3, 5, {}));

    EXPECT_EQ(matrix.row_count(), 3U);
    EXPECT_EQ(matrix.column_count(), 5U);
    EXPECT_EQ(matrix.value_count(), 0U);
    for (size_t i = 0; i < matrix.row_count(); ++i) {
        EXPECT_TRUE(matrix.row(i).empty());
        EXPECT_TRUE(matrix.row(i).columns.empty());
    }
}

TEST(CsrMatrixTest, BuildGroupsCellsByRowInColumnOrder)
{
    IntMatrix matrix;

    ASSERT_FALSE(matrix.build(4, 10,
        Entries {
            { 3, 7, 70 },
            { 0, 5, 50 },
            { 3, 1, 10 },
            { 1, 9, 90 },
            { 3, 4, 40 }
    }));

    EXPECT_EQ(cells(matrix, 0),
        (Cells {
            { 5, 50 }
    }));
    EXPECT_EQ(cells(matrix, 1),
        (Cells {
            { 9, 90 }
    }));
    EXPECT_TRUE(matrix.row(2).empty());
    EXPECT_EQ(cells(matrix, 3),
        (Cells {
            { 1, 10 },
            { 4, 40 },
            { 7, 70 }
    }));
    EXPECT_EQ(matrix.row(3).size(), 3U);
    EXPECT_EQ(matrix.value_count(), 5U);
}

TEST(CsrMatrixTest, RowsAreContiguousInRowOrder)
{
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(3, 3,
        Entries {
            { 2, 0, 4 },
            { 0, 1, 1 },
            { 1, 0, 3 },
            { 0, 0, 2 }
    }));

    for (size_t row = 0; row + 1 < matrix.row_count(); ++row) {
        const auto view = matrix.row(row);
        const auto following = matrix.row(row + 1);
        EXPECT_EQ(view.values.data() + view.size(), following.values.data());
        EXPECT_EQ(view.columns.data() + view.size(), following.columns.data());
    }
}

TEST(CsrMatrixTest, BuildReplacesContents)
{
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(2, 2,
        Entries {
            { 0, 0, 1 },
            { 1, 1, 2 }
    }));

    ASSERT_FALSE(matrix.build(2, 2,
        Entries {
            { 1, 0, 3 }
    }));
    EXPECT_TRUE(matrix.row(0).empty());
    EXPECT_EQ(cells(matrix, 1),
        (Cells {
            { 0, 3 }
    }));

    ASSERT_FALSE(matrix.build(2, 2, {}));
    EXPECT_TRUE(matrix.row(1).empty());
    EXPECT_EQ(matrix.value_count(), 0U);
}

TEST(CsrMatrixTest, RowOutOfRangeIsInvalidAndKeepsContents)
{
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(2, 2,
        Entries {
            { 0, 0, 1 }
    }));

    EXPECT_EQ(matrix.build(2, 2,
                  Entries {
                      { 1, 0, 5 },
                      { 2, 0, 6 }
    }),
        std::make_error_code(std::errc::invalid_argument));

    EXPECT_EQ(cells(matrix, 0),
        (Cells {
            { 0, 1 }
    }));
    EXPECT_TRUE(matrix.row(1).empty());
}

TEST(CsrMatrixTest, ColumnOutOfRangeIsInvalidAndKeepsContents)
{
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(2, 2,
        Entries {
            { 0, 0, 1 }
    }));

    EXPECT_EQ(matrix.build(2, 2,
                  Entries {
                      { 1, 0, 5 },
                      { 1, 2, 6 }
    }),
        std::make_error_code(std::errc::invalid_argument));

    EXPECT_EQ(cells(matrix, 0),
        (Cells {
            { 0, 1 }
    }));
    EXPECT_TRUE(matrix.row(1).empty());
}

TEST(CsrMatrixTest, SameCellTwiceIsInvalidAndKeepsContents)
{
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(2, 3,
        Entries {
            { 0, 0, 1 }
    }));

    EXPECT_EQ(matrix.build(2, 3,
                  Entries {
                      { 1, 2, 5 },
                      { 0, 1, 6 },
                      { 1, 2, 7 }
    }),
        std::make_error_code(std::errc::invalid_argument));

    EXPECT_EQ(cells(matrix, 0),
        (Cells {
            { 0, 1 }
    }));
    EXPECT_TRUE(matrix.row(1).empty());
}

TEST(CsrMatrixTest, SameColumnInDifferentRowsIsValid)
{
    IntMatrix matrix;

    ASSERT_FALSE(matrix.build(2, 1,
        Entries {
            { 1, 0, 2 },
            { 0, 0, 1 }
    }));

    EXPECT_EQ(cells(matrix, 0),
        (Cells {
            { 0, 1 }
    }));
    EXPECT_EQ(cells(matrix, 1),
        (Cells {
            { 0, 2 }
    }));
}

TEST(CsrMatrixTest, CountsAbove32BitsAreTooLargeAndKeepContents)
{
    constexpr size_t max_32 = std::numeric_limits<uint32_t>::max();
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(1, 1,
        Entries {
            { 0, 0, 1 }
    }));

    // The row starts take one more element than there are rows.
    EXPECT_EQ(matrix.build(max_32, 1, {}), std::make_error_code(std::errc::value_too_large));
    EXPECT_EQ(matrix.build(SIZE_MAX, 1, {}), std::make_error_code(std::errc::value_too_large));
    if constexpr (sizeof(size_t) > sizeof(uint32_t)) {
        EXPECT_EQ(matrix.build(1, max_32 + 1, {}),
            std::make_error_code(std::errc::value_too_large));
    }

    EXPECT_EQ(matrix.row_count(), 1U);
    EXPECT_EQ(matrix.column_count(), 1U);
    EXPECT_EQ(cells(matrix, 0),
        (Cells {
            { 0, 1 }
    }));
}

TEST(CsrMatrixTest, BuildChangesSize)
{
    IntMatrix matrix;
    ASSERT_FALSE(matrix.build(1, 1,
        Entries {
            { 0, 0, 1 }
    }));

    ASSERT_FALSE(matrix.build(3, 4,
        Entries {
            { 2, 3, 2 }
    }));

    EXPECT_EQ(matrix.row_count(), 3U);
    EXPECT_EQ(matrix.column_count(), 4U);
    EXPECT_TRUE(matrix.row(0).empty());
    EXPECT_EQ(cells(matrix, 2),
        (Cells {
            { 3, 2 }
    }));
}

TEST(CsrMatrixTest, MovedFromMatrixHasNoRowsAndCanBeRebuilt)
{
    IntMatrix source;
    ASSERT_FALSE(source.build(2, 2,
        Entries {
            { 1, 0, 5 }
    }));

    const IntMatrix target = std::move(source);

    // NOLINTNEXTLINE(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.row_count(), 0U);
    ASSERT_FALSE(source.build(2, 2,
        Entries {
            { 1, 1, 6 }
    }));
    EXPECT_EQ(cells(source, 1),
        (Cells {
            { 1, 6 }
    }));
    EXPECT_EQ(cells(target, 1),
        (Cells {
            { 0, 5 }
    }));
}

TEST(CsrMatrixTest, MatrixWithoutRowsOrColumnsTakesNoEntries)
{
    IntMatrix no_rows;
    IntMatrix no_columns;

    EXPECT_FALSE(no_rows.build(0, 1, {}));
    EXPECT_FALSE(no_columns.build(1, 0, {}));
    EXPECT_EQ(no_rows.build(0, 1,
                  Entries {
                      { 0, 0, 1 }
    }),
        std::make_error_code(std::errc::invalid_argument));
    EXPECT_EQ(no_columns.build(1, 0,
                  Entries {
                      { 0, 0, 1 }
    }),
        std::make_error_code(std::errc::invalid_argument));
}

TEST(CsrMatrixTest, StoresValuesThatOwnMemory)
{
    // Longer than the small string buffer.
    const std::string first(100, 'a');
    const std::string second(100, 'b');
    using StringMatrix = CsrMatrix<std::string>;
    StringMatrix matrix;
    ASSERT_FALSE(matrix.build(2, 2,
        std::vector<StringMatrix::Entry> {
            { 1, 1, second },
            { 1, 0, first  }
    }));

    const StringMatrix copy = matrix;
    ASSERT_FALSE(matrix.build(2, 2, {}));

    EXPECT_EQ(to_vector(copy.row(1).values), (std::vector<std::string> { first, second }));
}

TEST(CsrMatrixTest, StoresValuesWithoutDefaultConstructor)
{
    using Matrix = CsrMatrix<NoDefault>;
    Matrix matrix;
    const std::vector<Matrix::Entry> entries {
        { 1, 0, NoDefault(4) },
        { 0, 0, NoDefault(3) }
    };

    ASSERT_FALSE(matrix.build(2, 1, entries));

    EXPECT_EQ(matrix.row(0).values[0].number, 3);
    EXPECT_EQ(matrix.row(1).values[0].number, 4);
}

TEST(CsrMatrixTest, StoresMoveOnlyValues)
{
    using Matrix = CsrMatrix<std::unique_ptr<int>>;
    Matrix matrix;
    std::vector<Matrix::Entry> entries;
    entries.push_back({ 0, 1, std::make_unique<int>(2) });
    entries.push_back({ 0, 0, std::make_unique<int>(1) });

    ASSERT_FALSE(matrix.build(1, 2, std::move(entries)));

    ASSERT_EQ(matrix.row(0).size(), 2U);
    EXPECT_EQ(*matrix.row(0).values[0], 1);
    EXPECT_EQ(*matrix.row(0).values[1], 2);
}

TEST(CsrMatrixTest, StoresPrivateElementOfItsOwner)
{
    NestedElementOwner owner;

    ASSERT_FALSE(owner.build(5));

    EXPECT_EQ(owner.first(), 5);
}

TEST(CsrMatrixTest, MatchesMapOfMaps)
{
    constexpr size_t row_count = 50;
    constexpr size_t column_count = 200;
    // Fixed seed, so that a failure repeats.
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp)
    std::mt19937 random(1);
    std::uniform_int_distribution<size_t> random_row(0, row_count - 1);
    std::uniform_int_distribution<size_t> random_column(0, column_count - 1);
    for (const int entry_count : { 1, 10, 100, 5'000 }) {
        Entries entries;
        std::vector<std::map<uint32_t, int>> expected(row_count);
        for (int value = 0; value < entry_count; ++value) {
            const size_t row = random_row(random);
            const size_t column = random_column(random);
            if (expected[row].emplace(column, value).second) {
                entries.push_back({ row, column, value });
            }
        }
        IntMatrix matrix;

        ASSERT_FALSE(matrix.build(row_count, column_count, entries));

        for (size_t row = 0; row < row_count; ++row) {
            EXPECT_EQ(cells(matrix, row), (Cells { expected[row].begin(), expected[row].end() }))
                << "row " << row;
        }
    }
}

TEST(CsrMatrixTest, RejectsValuesItCannotStoreContiguously)
{
    EXPECT_TRUE(Storable<uint32_t>);
    EXPECT_TRUE(Storable<std::string>);
    EXPECT_FALSE(Storable<bool>);
    EXPECT_FALSE(Storable<int &>);
    EXPECT_TRUE(Storable<std::unique_ptr<int>>);
    EXPECT_FALSE(Storable<std::mutex>);
}
