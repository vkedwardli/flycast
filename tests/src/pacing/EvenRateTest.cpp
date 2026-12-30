/*
	Copyright 2026 Edward Li

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#include "gtest/gtest.h"
#include "pacing/even_rate.h"

#include <vector>

using pacing::bestRate;
using pacing::fitsEvenly;

TEST(EvenRateTest, Fits)
{
	EXPECT_TRUE(fitsEvenly(59.94, 60));
	EXPECT_TRUE(fitsEvenly(59.94, 120));
	EXPECT_TRUE(fitsEvenly(29.97, 120));
	EXPECT_TRUE(fitsEvenly(50, 100));
	EXPECT_TRUE(fitsEvenly(25, 75));
	EXPECT_FALSE(fitsEvenly(50, 60));
	EXPECT_FALSE(fitsEvenly(50, 75));
	EXPECT_FALSE(fitsEvenly(50, 120));
	EXPECT_FALSE(fitsEvenly(25, 120));
	EXPECT_FALSE(fitsEvenly(59.94, 144));
	// Too slow for every frame
	EXPECT_FALSE(fitsEvenly(59.94, 30));
	// Unknown
	EXPECT_TRUE(fitsEvenly(0, 120));
	EXPECT_TRUE(fitsEvenly(50, 0));
}

TEST(EvenRateTest, Best)
{
	const std::vector<int> rates { 120, 100, 75, 60, 30, 25, 24 };
	EXPECT_EQ(100, bestRate(50, rates));
	EXPECT_EQ(120, bestRate(59.94, rates));
	EXPECT_EQ(50, bestRate(50, std::vector<int> { 60, 50 }));
	EXPECT_EQ(0, bestRate(50, std::vector<int> { 60, 75 }));
}
