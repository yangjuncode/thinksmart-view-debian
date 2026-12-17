// SPDX-License-Identifier: GPL-3.0-or-later
#include "processor.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

static void continuity(int quantum, bool readFirst) {
    Processor p({false, false});
    std::vector<int16_t> in(quantum), out(quantum);
    std::vector<int16_t> expected, stream;
    int base = 0;
    for (int c = 0; c < 60; ++c) {
        for (int i = 0; i < quantum; ++i) {
            in[i] = int16_t(1000 + (base + i) % 20000);
            expected.push_back(in[i]);
        }
        bool early = readFirst && (c % 5) == 4;
        if (early) {
            p.read(out.data(), quantum);
            stream.insert(stream.end(), out.begin(), out.end());
        }
        assert(p.record(in.data(), quantum, 20));
        if (!early) {
            p.read(out.data(), quantum);
            stream.insert(stream.end(), out.begin(), out.end());
        }
        base += quantum;
    }
    int lead = 0;
    while (lead < (int)stream.size() && stream[lead] == 0) ++lead;
    assert(lead > 0 && lead <= quantum + 479);
    int tail = (int)stream.size() - lead;
    assert(tail > 0);
    for (int i = 0; i < tail; ++i) {
        assert(stream[lead + i] == expected[i]);
        assert(stream[lead + i] != 0);
    }
    p.clear();
    p.read(out.data(), quantum);
    assert(std::all_of(out.begin(), out.end(), [](int16_t s) { return s == 0; }));
}

int main() {
    for (int quantum : {128, 480, 1024, 2048, 4096}) {
        continuity(quantum, false);
        continuity(quantum, true);
    }
    for (bool aec : {false,true}) for (bool enhance : {false,true}) {
        Processor p({aec,enhance});
        int16_t input[480],output[480];
        bool audible=false;
        for (int i=0;i<100;i++) {
            for (int j=0;j<480;j++) input[j]=5000*sin(0.05*(i*480+j));
            if (i>50) assert(p.reference(input,480));
            assert(p.record(input,128,10));
            assert(p.record(input+128,352,10));
            p.read(output,480);
            audible |= std::any_of(output,output+480,[](int16_t s){return s!=0;});
        }
        assert(audible);
        p.clear();
        p.read(output,480);
        assert(std::all_of(output,output+480,[](int16_t s){return s==0;}));
    }
}
