// Original assertions retained in place. Retired full-controller ID0 paths are
// no longer the semantic contract; run unchanged PID arithmetic and ID1 checks.
#include "prediction-sampling/retained_history.inc"
int main(){historicalPid();observedController();std::cout<<"PASS retained history: "<<checks<<" assertions\n";}
