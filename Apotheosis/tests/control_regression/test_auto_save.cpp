#include "config/auto_save.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>
#include <cstdlib>
#include <iostream>
void check(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
void wait(int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);QTemporaryDir temp;check(temp.isValid(),"temporary settings folder");
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    QString path=temp.filePath("first.ini");int writes=0;
    ConfigAutoSaver saver([&]{QSaveFile file(path);check(file.open(QIODevice::WriteOnly),"profile opens for saving");file.write(QByteArray::number(++writes));check(file.commit(),"profile save commits atomically");});
    check(saver.enabled(),"existing installations keep automatic saving enabled by default");
    saver.changed();saver.setEnabled(false);wait(500);
    check(writes==0&&!QFile::exists(path),"turning off auto-save cancels already queued writes");
    saver.changed();saver.flush();wait(500);check(writes==0,"edits and automatic exit flush cannot write in manual mode");
    saver.flush(true);check(writes==1&&QFile::exists(path),"manual Save persists a profile with auto-save disabled");
    {ConfigAutoSaver restored([]{});check(!restored.enabled(),"manual-save preference survives a new application instance");}
    saver.setEnabled(true);for(int i=0;i<5;++i){saver.changed();wait(30);}wait(500);
    check(writes==2,"repeated edits coalesce into one save after editing settles");
    saver.changed();saver.cancel();path=temp.filePath("second.ini");wait(500);
    check(!QFile::exists(path)&&writes==2,"switching profiles cannot run an old pending save on the next profile");
    saver.flush(true);check(writes==3&&QFile::exists(path),"new profile can still be saved explicitly");
    std::cout<<"PASS auto-save preference, pending-write cancellation, manual Save, debounce and profile isolation\n";
}
