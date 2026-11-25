//! Timelines: .ktimeline assets (animation, activation, property, audio,
//! camera, signal and nested tracks), directors, cutscene helpers.
pub const name = "timeline";
pub const files = [_][]const u8{
    "engine/timeline/timeline.c",
    "engine/timeline/timeline_director.c",
};
pub const tests = [_][]const u8{"timeline"};
