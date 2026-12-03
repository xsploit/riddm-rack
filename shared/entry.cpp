#include "plugin.h"
#include "public.sdk/source/main/pluginfactory.h"

using namespace Steinberg;

BEGIN_FACTORY_DEF("Grain Relay", "", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(relay::processorUid), PClassInfo::kManyInstances,
    kVstAudioEffectClass, "Grain Relay", Vst::kDistributable,
    "Instrument|Synth", "0.1.0", kVstVersionString, relay::Processor::createInstance)
DEF_CLASS2(INLINE_UID_FROM_FUID(relay::controllerUid), PClassInfo::kManyInstances,
    kVstComponentControllerClass, "Grain Relay Controller", 0,
    "", "0.1.0", kVstVersionString, relay::Controller::createInstance)
END_FACTORY
