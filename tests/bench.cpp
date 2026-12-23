#include "../dsp/FeedbackSuppressor.h"
#include <chrono>
#include <cstdio>
#include <random>
int main(){
  for (double fs : {44100.0, 48000.0, 96000.0}) for (int ch : {1,2}) {
    fbs::FeedbackSuppressor s; s.prepare(fs, ch); fbs::Params p; p.maxNotches = 24; s.setParams(p);
    std::mt19937 r(1); std::normal_distribution<float> nd(0,0.05f);
    const int B=32; std::vector<float> a(B), b(B); double t=0; const double secs=60;
    long blocks=(long)(secs*fs/B); double ph=0;
    for (long i=0;i<blocks;++i){ for(int k=0;k<B;++k){ ph+=2*M_PI*1000/fs; float tone = (i*B > fs*5) ? 0.3f*std::sin(ph) : 0.f; a[k]=nd(r)+tone; b[k]=a[k]; }
      auto t0=std::chrono::steady_clock::now(); s.process(a.data(), ch==2?b.data():nullptr, B); t+=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count(); }
    fbs::NotchInfo ni[32]; int c=s.getNotches(ni,32);
    std::printf("fs %.0f ch %d: %.3f%% of one core (buffer 32), notches %d", fs, ch, 100*t/secs, c);
    for(int i=0;i<c;++i) std::printf(" %.1fHz/-%.0f", ni[i].freq, ni[i].depth); std::printf("\n");
  }
}
