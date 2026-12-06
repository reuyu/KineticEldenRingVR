#pragma once
// Scripted hand motion, for unattended in-game test runs (no human, no controllers).
//
// Replays keyframed controller poses and grip/trigger values from a text file in place of
// the live controllers, so a physics change can be checked in the game with SteamVR's null
// HMD and the result read from ERVR.log. Off unless [Experimental] HandScript names a file.
// It drives the player's hands for real, so it is never enabled by default.
//
// File format, one keyframe per line ('#' starts a comment):
//   <time s> <R|L> <x> <y> <z> <yaw> <pitch> <roll> <grip 0..1> <trigger 0..1>
// x right, y up, z forward (metres) relative to the head, in the head's yaw frame taken when
// the script starts; yaw/pitch/roll in degrees (yaw left positive, pitch up positive), applied
// to a controller pointing forward. Values between keyframes are interpolated linearly.
// <R|L|H>: right hand, left hand, or the head (the camera; 0 0 0 0 0 0 = where it was at the start).
// Head keyframes move only the view (hands keep their place); grip/trigger are ignored for H.
//   loop <seconds>    repeat the whole script with this period
//   repeat <count>    stop after this many passes (default 1, or forever with loop and no count)
#include "vr_backend.h"

namespace ervr {
// Replaces tr.hand[] and the grip/trigger of a scripted hand once the player is in the world.
// Called on the VR worker thread right after a successful Poll.
void HandScriptApply(VRTracking& tr, VRInputState& in);
bool HandScriptActive();
// The script has started moving the hands and has not finished (game thread safe).
bool HandScriptRunning();
// True while a running script moves the head (H keyframes): the first-person recentring must hold still, or it
// snaps the play-space origin after the moved head and drags the hands with it.
bool HandScriptMovesHead();
// Called when Poll fails: logs (rate-limited) that the script is waiting on the XR session.
void HandScriptPollFailed();
// The script's frame in tracking space once it started: the head position and yaw it took at the start.
bool HandScriptFrame(Vec3* origin, float* yaw);
}
