//! Celestial systems: calendars, suns (a lattice of them on plane worlds),
//! moons, stars and tides as pure functions of world time; Earth's Sun,
//! Moon and bright stars from low-precision ephemerides and the Yale Bright
//! Star Catalogue.
pub const name = "celestial";
pub const files = [_][]const u8{
    "engine/celestial/celestial_calendar.c",
    "engine/celestial/celestial_desc.c",
    "engine/celestial/celestial_eval.c",
    "engine/celestial/celestial_stars.c",
    "engine/celestial/celestial_shape.c",
};
pub const tests = [_][]const u8{"celestial"};
