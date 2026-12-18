#pragma once
// The strip count of jpeg.cpp's DecodeStrips8, learned for each power state (jpegtune.cpp).
namespace deneb::jpegtune {

struct Choice {
    int strips = 1;
    int state = -1;      // the power state learned for; -1: nothing learned from this decode
    bool trial = false;  // a neighbour of the state's best count
};

// The share of a one-pass decode the slowest of n strips takes when each first Huffman-decodes the rows above it
// (h: the Huffman share of the decode): h / (1 - (1 - h)^n), what StripBounds balances the strips for.
double StripModel(double h, int n);

// The strips for the next decode. rule: the fixed rule's count (used while tuning is off, the power mode unknown);
// most: the most strips allowed now (>= 2); limited: the calling thread has a thread limit of its own (ThreadLimited),
// so its time is not learned from.
Choice Choose(int rule, int most, bool limited);

// The decode done: ms its time, msamples the million samples decoded (pixels times the components kept by the
// subsampling), h the Huffman share its strips were cut for, alone whether nothing else of the process ran with it.
// Learns from it when it counts, and keeps it for LastJpegStripDecode.
void Finish(const Choice& c, double ms, double msamples, double h, bool alone);

}  // namespace deneb::jpegtune
