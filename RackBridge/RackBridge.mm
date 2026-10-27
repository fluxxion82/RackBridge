#include "RackBridge.h"
#include "IPlug_include_in_plug_src.h"

#include <algorithm>

#ifdef FRAMEWORK_BUILD
#import <AUv3Framework/RackBridge-Swift.h>
#import <AUv3Framework/RackBridge-Shared.h>
#else
#import <RackBridge-Swift.h>
#endif

const NSInteger kScopeBufferSize = SCOPE_BUFFER_SIZE;

RackBridge::RackBridge(const InstanceInfo& info)
: Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  GetParam(kParamGain)->InitDouble("Gain", 100., 0., 100.0, 0.01, "%");
  
  MakeDefaultPreset();
}

void RackBridge::OnIdle()
{
  mScopeSender.TransmitData(*this);
}

void* RackBridge::OpenWindow(void* pParent)
{
  PLATFORM_VIEW* platformParent = (PLATFORM_VIEW*) pParent;
  auto* vc = [[RackBridgeViewController alloc] initWithEditorDelegateAndBundleID: this : GetBundleID()];
  mViewController = vc;
  vc.view.frame = MAKERECT(0.f, 0.f, (float) PLUG_WIDTH, (float) PLUG_HEIGHT);
  [platformParent addSubview:vc.view];
  
  OnUIOpen();
  
  return vc.view;
}

void RackBridge::OnParentWindowResize(int width, int height)
{
  auto* vc = (RackBridgeViewController*) mViewController;
  vc.view.frame = MAKERECT(0.f, 0.f, (float) width, (float) height);
}

// AUv3 only
bool RackBridge::OnHostRequestingSupportedViewConfiguration(int width, int height)
{
#ifdef OS_MAC
  // Logic/GB offer one option with 0w, 0h, and if we allow that, our AUv3 has "our" size as its 100% setting
  return ((width + height) == 0);
#else
  return true;
#endif
}

void RackBridge::ProcessBlock(sample** inputs, sample** outputs, int nFrames)
{
  for (int c = 0; c < NOutChansConnected(); ++c) std::fill(outputs[c], outputs[c] + nFrames, 0.0);
}

bool RackBridge::OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData)
{
  if (msgTag == kMsgTagHello)
  {
    DBGMSG("MsgTagHello received on C++ side\n");
    return true;
  }
  else if(msgTag == kMsgTagRestorePreset)
  {
    RestorePreset(ctrlTag);
  }
  
  return CocoaEditorDelegate::OnMessage(msgTag, ctrlTag, dataSize, pData);
}
