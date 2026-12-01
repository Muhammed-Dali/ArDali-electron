import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";
export class DaliNiraNewTabParent extends JSWindowActorParent {
 receiveMessage(message){
  try{return DaliNiraHostRegistry.service("DngNewTab").receive(this,message);}
  catch(e){return {ok:false};}
 }
}
