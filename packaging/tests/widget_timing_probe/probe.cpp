#include "widgets/primitives.hpp"
#include "app/theme.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QTimer>
#include <QThread>
#include <QDir>
#include <QFileInfo>
#include <iostream>
#include <algorithm>
using namespace stsync::desktop;
int main(int argc,char**argv){
 if(argc!=3)return 3;
 const QString file=QDir::cleanPath(QDir::fromNativeSeparators(QString::fromUtf8(argv[2])));
 const QString lexicalRoot=QDir::cleanPath(QStringLiteral(STSYNC_TEST_BUILD_ROOT));
 if(!QDir::isAbsolutePath(file)||!file.startsWith(lexicalRoot+"/",Qt::CaseInsensitive))return 4;
 const QString root=QFileInfo(lexicalRoot).canonicalFilePath();
 const QFileInfo settings(file);
 const QString parent=QFileInfo(settings.absolutePath()).canonicalFilePath();
 if(root.isEmpty()||parent.isEmpty()||!parent.startsWith(root+"/",Qt::CaseInsensitive)||settings.exists()||settings.isSymbolicLink()||settings.isJunction())return 4;
 qputenv("STSYNC_SETTINGS_FILE",QByteArray(argv[2]));
 QApplication app(argc,argv);
 QWidget host;host.resize(400,200);host.show();
 Button button(QStringLiteral("probe"),&host);button.hide();
 SpringMenu menu(&host);menu.addAction(QStringLiteral("probe"));
 const bool nested=QByteArray(argv[1])=="pump";
 QElapsedTimer clock,heart;clock.start();heart.start();
 qint64 maxGap=0,maxProcess=0,maxSleep=0;int beats=0;
 QTimer heartbeat;heartbeat.setTimerType(Qt::PreciseTimer);heartbeat.setInterval(8);
 QObject::connect(&heartbeat,&QTimer::timeout,[&]{maxGap=std::max(maxGap,heart.restart());++beats;});heartbeat.start();
 const auto pump=[&](int ms){QElapsedTimer t;t.start();while(t.elapsed()<ms){QElapsedTimer op;op.start();QCoreApplication::processEvents(QEventLoop::AllEvents,5);maxProcess=std::max(maxProcess,op.elapsed());op.restart();QThread::msleep(2);maxSleep=std::max(maxSleep,op.elapsed());}};
 double early=0,settled=0,lowest=1; qint64 hoverMs=0,menuMs=-1;
 QElapsedTimer hoverClock,menuClock;
 QTimer sampler;sampler.setTimerType(Qt::PreciseTimer);sampler.setInterval(8);
 QObject::connect(&sampler,&QTimer::timeout,[&]{if(menu.isVisible()){lowest=std::min(lowest,menu.windowOpacity());if(menuMs<0&&menu.windowOpacity()>.99&&!menu.revealRunning())menuMs=menuClock.elapsed();}});
 const auto finish=[&]{
  const bool hoverPass=early>=0&&early<.9&&settled>.9;
  const bool menuPass=menu.isVisible()&&menuMs>=0&&menu.windowOpacity()>.99&&(lowest>.98||menuMs<=400);
  std::cout<<"mode="<<(nested?"pump":"normal")<<" hover_early="<<early<<" hover_late="<<settled<<" hover_ms="<<hoverMs<<" hover_pass="<<hoverPass<<" menu_low="<<lowest<<" menu_settled_ms="<<menuMs<<" menu_pass="<<menuPass<<" beats="<<beats<<" max_timer_gap_ms="<<maxGap<<" max_process_ms="<<maxProcess<<" max_sleep_ms="<<maxSleep<<std::endl;
  menu.hide();app.quit();
 };
 QTimer::singleShot(500,&app,[&]{
  maxGap=0;heart.restart();hoverClock.start();
  QEnterEvent enter(QPointF(1,1),QPointF(1,1),QPointF(1,1));QApplication::sendEvent(&button,&enter);
  if(nested){
   pump(20);early=button.hoverAmount();pump(260);settled=button.hoverAmount();hoverMs=hoverClock.elapsed();
   menuClock.start();menu.popup(host.mapToGlobal(QPoint(12,12)));sampler.start();
   while(menuClock.elapsed()<450)pump(10);
   finish();
  }else{
   QTimer::singleShot(20,&app,[&]{early=button.hoverAmount();});
   QTimer::singleShot(280,&app,[&]{settled=button.hoverAmount();hoverMs=hoverClock.elapsed();menuClock.start();menu.popup(host.mapToGlobal(QPoint(12,12)));sampler.start();QTimer::singleShot(450,&app,finish);});
  }
 });
 QTimer::singleShot(10000,&app,&QCoreApplication::quit);
 return app.exec();
}
