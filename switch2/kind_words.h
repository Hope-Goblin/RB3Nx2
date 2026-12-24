// SPDX-License-Identifier: GPL-2.0-only
// This port asks for no donations. The launcher suggests something better, a
// different one each time it opens.
#pragma once
#include <array>
#include <string_view>

namespace band3::nx2 {
inline constexpr std::string_view kindIntro="If you like this port, consider";
inline constexpr std::array<std::string_view,30> kindWords{
    "Donating to your local food bank.",
    "Calling your grandma. She has stories.",
    "Adopting a dog or cat from a local shelter.",
    "Smiling at a stranger today.",
    "Helping to cook a meal at a homeless shelter.",
    "Checking in on a neighbor who lives alone.",
    "Texting that friend you keep meaning to text.",
    "Donating blood, if you are able to.",
    "Planting a tree. Or watering one.",
    "Picking up some litter on your next walk.",
    "Giving the clothes you never wear a second life.",
    "Teaching someone their first chord.",
    "Thanking a teacher who changed your path.",
    "Reading a book to a kid.",
    "Fostering a pet until it finds a home.",
    "Learning CPR. One afternoon can save a life.",
    "Volunteering for one hour this week.",
    "Paying for a stranger's coffee.",
    "Visiting someone in a nursing home.",
    "Giving an old instrument to a school.",
    "Going to see a local band. Buy the shirt.",
    "Telling someone why you are glad they exist.",
    "Putting out water for the birds on a hot day.",
    "Saying sorry first.",
    "Leaving a kind review for a small shop you love.",
    "Carrying the groceries for someone.",
    "Letting someone go ahead of you in line.",
    "Asking someone how they are, and then listening.",
    "Making soup for a friend who is having a rough week.",
    "Passing the guitar. Everyone gets a song.",
};
}
