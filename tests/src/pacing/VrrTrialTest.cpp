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
#include "pacing/vrr_trial.h"

using pacing::VrrTrial;

class VrrTrialTest : public ::testing::Test
{
protected:
	static constexpr int64_t Step = 500'000'000;
	VrrTrial trial;
	int64_t now = 1;

	bool step(bool allowed, bool variable) {
		now += Step;
		return trial.update(now, allowed, variable);
	}
	// How many of the next steps let frames tear
	int count(int steps, bool variable)
	{
		int n = 0;
		while (steps-- > 0)
			n += step(true, variable);
		return n;
	}
};

TEST_F(VrrTrialTest, NotAllowed)
{
	for (int i = 0; i < 100; i++)
		ASSERT_FALSE(step(false, i % 2 != 0));
}

TEST_F(VrrTrialTest, StaysOnWhenTheScreenFollows)
{
	ASSERT_TRUE(step(true, false));
	ASSERT_TRUE(trial.trying());
	ASSERT_EQ(1000, count(1000, true));
	ASSERT_FALSE(trial.trying());
}

TEST_F(VrrTrialTest, GivesUpOnASteadyScreen)
{
	// Three short tries, then never again
	const int steps = count(1000, false);
	ASSERT_EQ(VrrTrial::MaxFailures * (int)(VrrTrial::TryTime / Step), steps);
	ASSERT_EQ(0, count(1000, false));
}

TEST_F(VrrTrialTest, TriesAgainAfterAChange)
{
	count(1000, false);
	ASSERT_TRUE(trial.gaveUp());
	trial.reset();
	ASSERT_TRUE(step(true, false));
	ASSERT_EQ(1, trial.number());
}

TEST_F(VrrTrialTest, AnotherProgramInFrontChangesNothing)
{
	count(1000, false);
	ASSERT_FALSE(step(false, false));
	ASSERT_EQ(0, count(1000, false));
}

TEST_F(VrrTrialTest, AnInterruptedTryDoesNotCount)
{
	step(true, false);
	step(true, false);
	ASSERT_FALSE(step(false, false));
	ASSERT_TRUE(step(true, false));
	ASSERT_EQ(1, trial.number());
	// A menu stops the updates
	now += 60'000'000'000;
	ASSERT_TRUE(step(true, false));
	// All of its time is still left
	ASSERT_EQ((int)(VrrTrial::TryTime / Step) - 1, count(20, false));
	ASSERT_EQ(2, trial.number());
}

TEST_F(VrrTrialTest, GoesBackWhenTheScreenStopsFollowing)
{
	step(true, false);
	ASSERT_TRUE(step(true, true));
	ASSERT_FALSE(step(true, false));
	// Not at once again
	ASSERT_EQ(0, count((int)(VrrTrial::Pause / Step) - 1, false));
	ASSERT_TRUE(step(true, false));
}

TEST_F(VrrTrialTest, LeavesAScreenAloneThatAlreadyFollows)
{
	ASSERT_EQ(0, count(1000, true));
}
