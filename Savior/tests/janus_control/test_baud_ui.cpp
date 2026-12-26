#include "hardware/JanusBaudCombo.h"
#include <QApplication>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)

int main(int argc,char** argv)
{
    qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    QComboBox box;
    unsigned writes=0;
    QObject::connect(&box,&QComboBox::currentIndexChanged,[&]{++writes;});
    for (unsigned saved : {12500000u,12000000u,8000000u,6000000u,10000000u,2500000u}) {
        selectJanusBaud(&box,saved);
        CHECK(box.currentData().toUInt()==saved && writes==0);
        const bool enabled=box.model()->flags(box.model()->index(box.currentIndex(),0))&Qt::ItemIsEnabled;
        CHECK(enabled==janus::isSerialTargetBaudSupported(saved));
        CHECK(box.count()==int(janus::kSerialBaudPresets.size())+
            (saved==12500000 || saved==12000000 || saved==8000000 || saved==2500000));
    }
    selectJanusBaud(&box,12500000);
    box.setCurrentIndex(box.findData(10000000u));
    CHECK(box.currentData().toUInt()==10000000 && writes==1);
    std::puts("PASS: old invalid baud stays visible and disabled; loading does not rewrite settings; choosing 10M emits one change");
}
