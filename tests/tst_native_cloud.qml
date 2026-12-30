import QtQuick 2.3
import QtTest 1.0
import "../resources/sony-cloud" as Cloud
Item {
 width:480;height:800
 Cloud.NativeCloud {id:app;visible:true;page:"player"}
 TestCase {
  name:"NativeCloudInteraction";when:windowShown
  function init(){app.visible=true;app.page="player";app.coverMode=false;}
  function test_volume_only_after_change(){
   app.volumeSeen=-1;app.volumeVisible=false;
   app.consume({active:true,revision:1,lyricRevision:0,volumeRevision:10,player:{volume:31}});verify(!app.volumeVisible);
   app.consume({active:true,revision:1,lyricRevision:0,volumeRevision:11,player:{volume:32}});verify(app.volumeVisible);compare(app.popupVolume,32);
   wait(1100);app.consume({active:true,revision:1,lyricRevision:0,volumeRevision:12,player:{volume:33}});wait(600);verify(app.volumeVisible);wait(1100);verify(!app.volumeVisible);
  }
  function test_fullscreen_volume_layer(){app.coverMode=true;app.showVolume(31);var popup=findChild(app,"ZX300VolumePopup"),full=findChild(app,"ZX300FullCover");verify(popup.visible&&popup.z>full.z);app.volumeVisible=false;}
  function test_cover_small_touch_jitter(){mousePress(app,240,300);mouseMove(app,248,305,40);mouseRelease(app,248,305);verify(app.coverMode);app.coverMode=false;}
  function test_cover_tap_without_art(){mouseClick(app,240,300);wait(200);verify(app.coverMode);var full=findChild(app,"ZX300FullCover");verify(full.visible);mouseClick(app,240,400);verify(!app.coverMode);}
 }
 TestCase {
  name:"NativeCloudNavBackContrast";when:windowShown
  function resetApp(){
   app.api="";app.rows=[];app.history=[];app.coverMode=false;app.analysisOpen=false;app.playerReveal=1;
   app.sessionData={player:{volume:31,song:{id:"42",name:"测试歌曲",artist:"测试",duration:180},running:true,paused:false},queue:[]};
   app.navBackLightSample=false;app.navBackLightArtwork="";
   var cover=findChild(app,"CloudCatalogCover");
   if(cover){cover.pressure=2;cover.checking=false;cover.decodePixels=0;}
   var fade=findChild(app,"CloudCoverFade");
   if(fade)fade.sampledArtwork="";
   app.page="player";app.visible=true;
  }
  function loadFixture(bounded){
   var root=Qt.resolvedUrl("../");
   var songId="../tools/native-cloud/tests/artwork-fixture.png?";
   var player={volume:31,song:{id:songId,name:"Fixture",artist:"测试",duration:180},running:true,paused:false};
   if(bounded)player.catalog={total:1,index:0};
   app.sessionData={player:player,queue:[]};
   app.api=root;
   var url=app.art(songId);verify(url!=="");
   if(bounded){
    // Host tests have no analysis-health service; grant the existing cover budget.
    var cover=findChild(app,"CloudCatalogCover");verify(!!cover,"CloudCatalogCover exists");
    cover.checking=true;cover.decodePixels=240;cover.pressure=0;
   }
   return url;
  }
  function init(){resetApp();}
  function cleanup(){resetApp();wait(0);}
  function test_nav_back_contrast_threshold(){
   verify(app.navBackNeedsDarkInk(255,255,255),"white artwork must choose dark ink");
   verify(app.navBackNeedsDarkInk(248,200,220),"light pastel artwork must choose dark ink");
   verify(app.navBackNeedsDarkInk(125,125,125),"gray just above the contrast crossover chooses dark ink");
   verify(!app.navBackNeedsDarkInk(124,124,124),"gray just below the contrast crossover keeps light ink");
   verify(!app.navBackNeedsDarkInk(32,30,42),"dark artwork keeps light ink");
   verify(!app.navBackNeedsDarkInk(0,0,0),"black artwork keeps light ink");
  }
  function test_nav_back_only_samples_local_top_left(){
   var pixels=[],i,x,y,at;
   for(i=0;i<256;i++)pixels.push(8,8,8,255);
   for(y=0;y<3;y++)for(x=0;x<3;x++){at=(y*16+x)*4;pixels[at]=250;pixels[at+1]=248;pixels[at+2]=252;}
   verify(app.navBackLocalSample(pixels,16),"bright top-left corner on a dark cover needs dark ink");
   for(i=0;i<256;i++){pixels[i*4]=250;pixels[i*4+1]=248;pixels[i*4+2]=252;}
   for(y=0;y<3;y++)for(x=0;x<3;x++){at=(y*16+x)*4;pixels[at]=20;pixels[at+1]=20;pixels[at+2]=24;}
   verify(!app.navBackLocalSample(pixels,16),"dark top-left corner on a bright cover keeps light ink");
   verify(!app.navBackLocalSample(null,16),"missing pixels keep light ink");
   verify(!app.navBackLocalSample(pixels,2),"undersized samples keep light ink");
  }
  function test_nav_back_ink_binding(){
   var back=findChild(app,"CloudNavBack");verify(!!back,"CloudNavBack Loader exists");verify(!!back.item,"glyph Canvas exists");
   var url=loadFixture(false);
   verify(!app.boundedArtwork);
   var waited=0;
   while(waited<2500&&!(app.navBackLightSample&&app.navBackLightArtwork===url&&app.navBackCoverShown)){wait(50);waited+=50;}
   verify(app.navBackCoverShown,"drawn Canvas cover is shown under the button");
   verify(app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.baseInk));verify(Qt.colorEqual(back.item.ink,app.baseInk));
   app.navBackLightSample=false;
   verify(!app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.primary));verify(Qt.colorEqual(back.item.ink,app.primary));
   app.navBackLightSample=true;app.navBackLightArtwork="test://nav/art/stale";
   verify(!app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.primary));
   app.navBackLightArtwork=url;
   verify(app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.baseInk));
   app.navBackLightArtwork="";
   verify(!app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.primary));
   app.navBackLightArtwork=url;
   app.playerReveal=0.5;
   verify(!app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.primary));
   app.playerReveal=0.99;
   verify(app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.baseInk));
   app.page="home";
   verify(!app.mediaPage);verify(!app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.primary));
   app.page="lyrics";
   verify(app.mediaPage);verify(app.navBackCoverShown);verify(app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.baseInk));
   app.page="player";
   verify(app.navBackOnLight);
   // Switching the same song to bounded hides the Canvas; its sample must not
   // darken the icon until the catalog Image is Ready and shown.
   app.sessionData={player:{volume:31,song:{id:"../tools/native-cloud/tests/artwork-fixture.png?",name:"Fixture",artist:"测试",duration:180},catalog:{total:1,index:0}},queue:[]};
   verify(app.boundedArtwork);
   verify(app.navBackLightSample&&app.navBackLightArtwork===url,"Canvas sample is retained while the bounded cover loads");
   verify(!app.navBackCoverShown,"bounded cover is not shown before its Image is Ready");
   verify(!app.navBackOnLight);verify(Qt.colorEqual(back.ink,app.primary));verify(Qt.colorEqual(back.item.ink,app.primary));
  }
  function test_nav_back_canvas_cover_samples_local_artwork(){
   var url=loadFixture(false);verify(!app.boundedArtwork);
   var waited=0;
   while(waited<2500&&!(app.navBackLightSample&&app.navBackLightArtwork===url&&app.navBackCoverShown)){wait(50);waited+=50;}
   var fade=findChild(app,"CloudCoverFade");verify(!!fade,"non-bounded Canvas cover exists");
   verify(fade.sampledArtwork===url,"Canvas cover sampled the current artwork");
   verify(fade.shownArtwork===url,"Canvas cover painted the current artwork");
   verify(app.navBackLightSample,"light top-left of the Canvas cover chooses dark ink");
   verify(app.navBackLightArtwork===url,"Canvas sample is tagged with the exact artwork URL");
   verify(app.navBackOnLight);
   verify(Qt.colorEqual(app.navBackInk,app.baseInk));
   var back=findChild(app,"CloudNavBack");verify(Qt.colorEqual(back.ink,app.baseInk));verify(Qt.colorEqual(back.item.ink,app.baseInk));
  }
  function test_nav_back_bounded_probe_samples_local_artwork(){
   var url=loadFixture(true);verify(app.boundedArtwork);
   var probe=findChild(app,"CloudNavBackProbe");verify(probe&&probe.active&&probe.item);
   var cover=findChild(app,"CloudCatalogCover");verify(!!cover);
   var waited=0;
   while(waited<2500&&!(cover.status===Image.Ready&&app.navBackCoverShown&&app.navBackLightSample&&app.navBackLightArtwork===url)){wait(50);waited+=50;}
   verify(cover.status===Image.Ready,"simulated health budget lets catalogCover decode the fixture");
   verify(probe.item.allowed,"probe loads only while the bounded Image is active");
   verify(probe.item.sampledArtwork===url,"bounded probe sampled the current artwork");
   verify(app.navBackLightSample,"light top-left of the bounded cover chooses dark ink");
   verify(app.navBackLightArtwork===url,"bounded sample is tagged with the exact artwork URL");
   verify(app.navBackCoverShown,"Ready bounded Image exposes its artwork");
   verify(app.navBackOnLight);
   verify(Qt.colorEqual(app.navBackInk,app.baseInk));
   var back=findChild(app,"CloudNavBack");verify(Qt.colorEqual(back.ink,app.baseInk));verify(Qt.colorEqual(back.item.ink,app.baseInk));
  }
  function test_nav_back_probe_only_for_bounded_media(){
   var probe=findChild(app,"CloudNavBackProbe");verify(!!probe,"CloudNavBackProbe Loader exists");
   verify(!app.boundedArtwork);verify(!probe.active);
   wait(20);verify(probe.item===null,"Canvas cover path does not create the probe");
   verify(findChild(app,"CloudCoverFade")!==null,"non-bounded player keeps the Canvas cover");
   app.sessionData={player:{volume:31,song:{id:"42",name:"缓存歌曲",artist:"测试",duration:180},catalog:{total:1,index:0}},queue:[]};
   verify(app.boundedArtwork);
   wait(20);
   verify(probe.active,"cached catalog activates the bounded probe");
   verify(probe.item!==null,"bounded probe creates its offscreen Canvas");
   verify(!probe.item.allowed,"bounded probe waits for the cover health budget");
   verify(probe.z<0,"probe stays behind the opaque background");
   compare(probe.x,0);compare(probe.y,0);compare(probe.width,16);compare(probe.height,16);
   var canvas=probe.item;
   compare(canvas.objectName,"CloudNavBackProbeCanvas");
   compare(canvas.width,16);compare(canvas.height,16);
   var at=canvas.mapToItem(app,0,0);compare(at.x,0);compare(at.y,0);
   verify(canvas.visible,"probe Canvas can paint while covered");
   verify(findChild(app,"CloudCoverFade")===null,"bounded player releases the Canvas cover");
   app.page="home";
   verify(!app.mediaPage);verify(app.boundedArtwork);
   wait(20);
   verify(!probe.active,"non-media page deactivates the bounded probe");
   verify(probe.item===null,"inactive probe Canvas is destroyed");
   app.page="player";
   resetApp();
   app.sessionData={player:{volume:31,song:{id:"42",name:"流式歌曲",artist:"测试",duration:180},offline:false},sourceQuality:{format:"flac"},queue:[]};
   verify(app.boundedArtwork,"streaming FLAC counts as bounded artwork");
   wait(20);
   verify(probe.active);verify(probe.item!==null);
   resetApp();
   verify(!app.boundedArtwork);
   wait(20);
   verify(!probe.active);verify(probe.item===null);
   verify(findChild(app,"CloudCoverFade")!==null,"returning to the Canvas path restores its cover");
  }
 }
 TestCase {
  name:"NativeCloudV8AccountAndKeyboard";when:windowShown
  function resetV8(){app.keyboard=false;app.coverMode=false;app.page="search";app.listing="";app.rows=[];app.offset=0;app.total=0;app.numbers=false;app.sessionData={player:{volume:31},queue:[]};}
  function init(){resetV8();}
  function cleanup(){resetV8();}
  function test_keyboard_grown_to_easier_targets(){
   app.keyboard=true;wait(30);
   var panel=findChild(app,"CloudKeyboard");verify(panel,"keyboard panel exists");
   compare(panel.y,270);compare(panel.height,530);verify(panel.y+panel.height<=800);
   var key=findChild(app,"CloudKey_q");verify(key,"letter key exists");
   compare(key.parent.width,46);compare(key.parent.height,66);
   var big=false;for(var i=0;i<key.parent.children.length;i++){
    var c=key.parent.children[i];if(c.font&&c.font.pixelSize>=30)big=true;
   }
   verify(big,"letter glyph is enlarged");
   var cand=findChild(app,"CloudCandidate1");verify(cand);compare(cand.parent.height,68);
   var ctl=findChild(app,"CloudKeyboardControl4");verify(ctl);compare(ctl.parent.height,78);verify(ctl.parent.width>=82);
   var hide=findChild(app,"CloudKeyboardHide");verify(hide);compare(hide.parent.height,54);
   var comp=findChild(app,"CloudComposition");verify(comp);compare(comp.font.pixelSize,26);
   app.keyboard=false;
  }
  function test_account_playlist_rows_allow_collected_marker(){
   app.parseRows("page\t0\t3\n10001\t12\t通勤歌单\t自建歌单\nc20001\t20\t收藏歌单\t收藏歌单\nbad\t1\t忽略\t忽略\n");
   compare(app.total,3);compare(app.offset,0);compare(app.rows.length,2);
   compare(app.rows[0].id,"10001");compare(app.rows[0].duration,12);compare(app.rows[0].name,"通勤歌单");
   compare(app.rows[1].id,"c20001");compare(app.rows[1].artist,"收藏歌单");
  }
  function test_library_exposes_account_playlists_entry(){
   app.page="library";wait(20);
   var entry=findChild(app,"CloudLibrary_my-playlists");verify(entry,"library keeps a dedicated My Playlists entry");
   var fav=findChild(app,"CloudLibrary_favorites");verify(fav,"local favorites remain separate");
   var charts=findChild(app,"CloudLibrary_playlists");verify(charts,"public charts remain separate");
  }
 }
}
