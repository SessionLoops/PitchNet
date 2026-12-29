// How often the chord track names a random progression right, from its true notes: common and extended chords, inversions, a melody
// on top, one note in ten wrong. g++ -O2 -std=c++17 chord_names.cpp ../../../Source/Audio/Polyphonic/Poly*.cpp -lpthread
#include <algorithm>
#include <map>
#include "../../../Source/Audio/Polyphonic/PolyChords.h"
#include <random>
#include <cstdio>
#include <cmath>
using namespace polyphonic; using V=std::vector<int>;
struct Q{const char*n;V v;};
int main(){
 std::vector<Q> simple={{"",{0,4,7}},{"m",{0,3,7}},{"7",{0,4,7,10}},{"maj7",{0,4,7,11}},{"m7",{0,3,7,10}},{"sus4",{0,5,7}},{"m7b5",{0,3,6,10}},{"dim7",{0,3,6,9}},{"6",{0,4,7,9}},{"add9",{0,4,7,14}},{"9",{0,4,7,10,14}},{"maj9",{0,4,7,11,14}},{"m9",{0,3,7,10,14}},{"5",{0,7}}};
 std::vector<Q> ext={{"13",{0,4,7,10,14,21}},{"13",{0,4,10,21}},{"13",{0,4,7,10,21}},{"m11",{0,3,7,10,14,17}},{"m11",{0,3,7,10,17}},{"7#9",{0,4,7,10,15}},{"7b9",{0,4,7,10,13}},{"7#5",{0,4,8,10}},{"7b5",{0,4,6,10}},{"maj9#11",{0,4,7,11,14,18}},{"maj7#11",{0,4,7,11,18}},{"maj13",{0,4,7,11,14,21}},{"maj13",{0,4,7,11,21}},{"9sus4",{0,5,7,10,14}},{"7b13",{0,4,7,10,20}},{"7#11",{0,4,7,10,18}},{"m6/9",{0,3,7,9,14}},{"m13",{0,3,7,10,14,21}},{"maj7#5",{0,4,8,11}},{"madd11",{0,3,7,17}},{"add11",{0,4,7,17}}};
 auto run=[&](const char*name,std::vector<Q>&set,int mel,double wrong,bool grid,bool show=false,double inv=0){
  std::mt19937 r(7); auto u=[&](double a,double b){return std::uniform_real_distribution<double>(a,b)(r);};
  double full=0,root=0,all=0; std::map<std::string,std::map<std::string,int>> conf;
  for(int it=0;it<400;++it){
   std::vector<ChordNote> ns; std::vector<std::pair<double,std::pair<int,Q>>> truth; double t=0;
   for(int c=0;c<8;++c){ const Q&q=set[r()%set.size()]; int rt=r()%12; double d=(1+r()%4)*0.5; if(d<1)d=1;
     bool drop5=q.v.size()>=5&&u(0,1)<.35; bool first=true; int low=u(0,1)<inv&&q.v.size()>1?q.v[1+r()%(q.v.size()>2?2:1)]:0;
     for(int i:q.v){ if(i==7&&drop5&&low!=7)continue; if(u(0,1)<wrong)continue; ChordNote n; n.midi=i==low?36+(rt+i)%12:48+(rt+i)%12+(u(0,1)<.4?12:0)+0.f; if(i>12&&n.midi<56)n.midi+=12; first=false; n.startSeconds=t+u(0,.03); n.endSeconds=t+d*u(.8,1.1); n.gain=std::pow(10,u(-8,0)/20); ns.push_back(n);}
     if(u(0,1)<wrong){ChordNote n; n.midi=60+r()%24; n.startSeconds=t;n.endSeconds=t+d*.7;n.gain=.4;ns.push_back(n);}
     if(mel){ static const int sc[]={0,2,4,5,7,9,11}; double m=t; while(m<t+d){double e=.25*(1+r()%2); ChordNote n; n.midi=72+sc[r()%7]; n.startSeconds=m;n.endSeconds=m+e*.95;n.gain=u(.4,1);ns.push_back(n);m+=e;} }
     truth.push_back({t+d*.5,{rt,q}}); t+=d; }
   ChordOptions o; if(grid)o.beatSeconds=.5; auto sp=detectChords(ns,o);
   for(auto&x:truth){ all++; for(auto&s:sp) if(x.first>=s.startSeconds&&x.first<s.endSeconds){ std::uint16_t m=0; for(int i:x.second.second.v)m|=1u<<(i%12); bool rr=s.chord.root==x.second.first; root+=rr; bool f=rr&&((s.chord.intervals|128)==(m|128)); full+=f; if(show)conf[x.second.second.n][rr?chordSuffix(s.chord.intervals):"other root"]++; break;} } }
  std::printf("%-34s root %.3f  whole chord %.3f\n",name,root/all,full/all);
  if(show)for(auto&a:conf){std::printf("   %-9s",a.first.c_str());std::vector<std::pair<int,std::string>>v;for(auto&b:a.second)v.push_back({b.second,b.first});std::sort(v.rbegin(),v.rend());int k=0;for(auto&b:v)if(k++<4)std::printf(" %s:%d",b.second.empty()?"maj":b.second.c_str(),b.first);std::puts("");}
 };
 run("common chords",simple,0,0,true); run("common, free time",simple,0,0,false); run("common + melody",simple,1,0,true); run("common, 10% notes wrong",simple,0,.1,true);
 run("common, half inverted",simple,0,0,true,false,.5); run("extended",ext,0,0,true); run("extended, free time",ext,0,0,false); run("extended, 10% notes wrong",ext,0,.1,true);
}
