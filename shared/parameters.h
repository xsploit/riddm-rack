#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace relay {

enum Param : std::uint32_t {
    waveA, indexA, motionA, shiftA, octaveA, levelA, patternA,
    waveB, indexB, motionB, shiftB, octaveB, levelB, patternB,
    fModeA, cutoffA, resA, envA, trackA,
    fModeB, cutoffB, resB, envB, trackB,
    route, shaper, drive, shaperPosition, spread, gain, voices,
    attackA, decayA, sustainA, releaseA,
    attackB, decayB, sustainB, releaseB,
    attackF, decayF, sustainF, releaseF,
    shapeA, rateA, depthA, targetA, syncA, oneShotA,
    shapeB, rateB, depthB, targetB, syncB, oneShotB,
    velocity, wheelDepth, pitchWheel, modWheel,
    glide, damper, scopeA, scopeB,
    soundSource, refWaveA, refWaveB, refOnA, refOnB, coarseA, coarseB, fineA, fineB,
    modPitch, modIndex, modShift, modLevel, modCutoff, modMotion, modCross,
    routeBFilter, routeAFilter, routeAShaper, routeIntoShaper,
    envInvert, refLegato, velocityAttack, velocityShift, velocityEnv, velocityMod, velocityScope,
    wheelIndex, wheelShift, wheelFilter, wheelMod, wheelScope,
    modOnA, modOnB, refEnvAmount, refVelocityA, refVelocityB, refBendRange,
    screamEnabled, screamDamageOn, screamDamage, screamType, screamP1, screamP2,
    screamCut, screamLow, screamMid, screamHigh, screamBody, screamRes, screamScale, screamAuto,
    screamBodyType, screamMaster,
    chorusEnabled, chorusDelay, chorusFeedback, chorusRate, chorusDepth, chorusSync, chorusMode,
    phaserEnabled, phaserFreq, phaserWidth, phaserSplit, phaserRate, phaserAmount, phaserFeedback, phaserSync,
    delayEnabled, delaySync, delayTime, delaySteps, delayTriplet, delayFeedback, delayPan, delayMix,
    eqEnabled, eqHighpass, eqHighpassFreq, eqHighShelf, eqHighShelfGain, eqHighShelfFreq,
    limiterEnabled, limiterInput, limiterOutput, limiterSoftClip, limiterSoftAmount, limiterAttack, limiterRelease,
    riffMacro, riffMacroEnabled, riffMacroMin, riffMacroMax,
    orderScream, orderChorus, orderPhaser, orderDelay, orderEq, orderLimit,
    limiterDetector,
    imagerEnabled, imagerLow, imagerHigh, imagerFrequency, imagerMonitor, orderImager,
    mEq1On, mEq1Cut,
    mEq1LoOn, mEq1LoFreq, mEq1LoGain, mEq1LoQ,
    mEq1P1On, mEq1P1Freq, mEq1P1Gain, mEq1P1Q,
    mEq1P2On, mEq1P2Freq, mEq1P2Gain, mEq1P2Q,
    mEq1HiOn, mEq1HiFreq, mEq1HiGain, mEq1HiQ,
    mEq1Order,
    mEq2On, mEq2Cut,
    mEq2LoOn, mEq2LoFreq, mEq2LoGain, mEq2LoQ,
    mEq2P1On, mEq2P1Freq, mEq2P1Gain, mEq2P1Q,
    mEq2P2On, mEq2P2Freq, mEq2P2Gain, mEq2P2Q,
    mEq2HiOn, mEq2HiFreq, mEq2HiGain, mEq2HiQ,
    mEq2Order,
    mEq3On, mEq3Cut,
    mEq3LoOn, mEq3LoFreq, mEq3LoGain, mEq3LoQ,
    mEq3P1On, mEq3P1Freq, mEq3P1Gain, mEq3P1Q,
    mEq3P2On, mEq3P2Freq, mEq3P2Gain, mEq3P2Q,
    mEq3HiOn, mEq3HiFreq, mEq3HiGain, mEq3HiQ,
    mEq3Order,
    mEq4On, mEq4Cut,
    mEq4LoOn, mEq4LoFreq, mEq4LoGain, mEq4LoQ,
    mEq4P1On, mEq4P1Freq, mEq4P1Gain, mEq4P1Q,
    mEq4P2On, mEq4P2Freq, mEq4P2Gain, mEq4P2Q,
    mEq4HiOn, mEq4HiFreq, mEq4HiGain, mEq4HiQ,
    mEq4Order,
    mEq5On, mEq5Cut,
    mEq5LoOn, mEq5LoFreq, mEq5LoGain, mEq5LoQ,
    mEq5P1On, mEq5P1Freq, mEq5P1Gain, mEq5P1Q,
    mEq5P2On, mEq5P2Freq, mEq5P2Gain, mEq5P2Q,
    mEq5HiOn, mEq5HiFreq, mEq5HiGain, mEq5HiQ,
    mEq5Order,
    rv7On, rv7Size, rv7Damping, rv7Decay, rv7Mix, rv7Order,
    rv7Algorithm, unisonOn, unisonVoices, unisonDetune, unisonMix, unisonOrder,
    subLevel, subOctave,
    rvPlateMode, rvPlateMix, rvPlateDecay, rvPlateDamp, rvPlateHighEq, rvPlateLowDamp, rvPlatePredelay,
    rvPlateGate, rvPlateEq, rvPlateGateThreshold, rvPlateGateDecay, rvPlateGateExternal,
    rvPlateGateHighPass, rvPlateGateAttack, rvPlateGateHold, rvPlateGateRelease, rvPlateEqLowGain,
    rvPlateEqLowFreq, rvPlateEqParamGain, rvPlateEqParamFreq, rvPlateEqParamQ, rvPlateOrder,
    mCompMode, mCompInput, mCompThreshold, mCompKnee, mCompRatio, mCompSolo,
    mCompAttack, mCompRelease, mCompAdapt, mCompOutput, mCompOrder,
    ottEnabled, ottDepth, ottThreshold, ottUpward, ottTime, ottGain, ottMix,
    ottInput, ottDownward,
    ottLowThreshold, ottLowGain, ottLowUp, ottLowDown,
    ottMidThreshold, ottMidGain, ottMidUp, ottMidDown,
    ottHighThreshold, ottHighGain, ottHighUp, ottHighDown,
    chorus2Enabled, chorus2Rate, chorus2Delay, chorus2Depth, chorus2Feedback, chorus2Mode, chorus2Sync, chorus2Order,
    bvEnabled, bvBands, bvShift,
    bvBand01, bvBand02, bvBand03, bvBand04, bvBand05, bvBand06, bvBand07, bvBand08,
    bvBand09, bvBand10, bvBand11, bvBand12, bvBand13, bvBand14, bvBand15, bvBand16,
    bvBand17, bvBand18, bvBand19, bvBand20, bvBand21, bvBand22, bvBand23, bvBand24,
    bvBand25, bvBand26, bvBand27, bvBand28, bvBand29, bvBand30, bvBand31, bvBand32,
    bvOrder, stereoSwapOn, stereoSwapOrder,
    ottCrossover,
    d11Enabled, d11Amount, d11Foldback, d11Order,
    bvVocoder, bvEmphasis, bvAttack, bvDecay, bvFreeze, bvMix, bvCenter, phaserMonoInput,
    sweeperDryOn, sweeperDryVolume, sweeperDryOrder,
    comp01Mode, comp01Ratio, comp01Threshold, comp01Attack, comp01Release, comp01Order,
    roomMode, roomMix, roomDecay, roomDamp, roomHighEq, roomSize, roomDiffusion,
    roomShape, roomErToLate, roomErLevel, roomPredelay, roomModAmount, roomOrder,
    sweeperFlanger, sweeperFreq, sweeperFreqCv, sweeperFreqCvSource, sweeperSpread,
    sweeperFeedback, sweeperWet, sweeperPolarity, sweeperMuteDry, sweeperStereo,
    rackRotary1, rackRotary2, rackRotary3, rackRotary4, rackSwitch1, rackSwitch2,
    rackRoute1, rackMin1, rackMax1, rackRoute2, rackMin2, rackMax2,
    rackRoute3, rackMin3, rackMax3, rackRoute4, rackMin4, rackMax4,
    rackRoute5, rackMin5, rackMax5, rackRoute6, rackMin6, rackMax6,
    rackRoute7, rackMin7, rackMax7, rackRoute8, rackMin8, rackMax8,
    rackRoute9, rackMin9, rackMax9, rackRoute10, rackMin10, rackMax10,
    rackRoute11, rackMin11, rackMax11,
    convolutionMode, convolutionMix, convolutionVariant, convolutionOrder,
    sweeperBandwidth, sweeperPhaserStages, sweeperLfoWave, sweeperLfoRate, sweeperLfoDepth,
    sweeperEnvelopeRate, sweeperEnvelopeDepth,
    sweeperCurvePoint1, sweeperCurvePoint2, sweeperCurvePoint3, sweeperCurvePoint4, sweeperCurvePoint5,
    quartetMode, quartetDelay, quartetDepth, quartetRate, quartetFeedback, quartetWidth, quartetMix,
    quartetStereo, quartetOrder,
    synchronousDelayEnabled, synchronousDelayAmount, synchronousDelayOrder, synchronousDelayFeedback,
    synchronousDelayDivision, synchronousDelayMaster,
    echoMode, echoOrder, echoWet, echoFeedback, echoRightFeedback, echoDiffuse, echoDiffuseSpread,
    echoDiffuseAmount, echoDrive, echoFilter, echoFrequency, echoResonance, echoDucking,
    echoFilterCvSource, echoFilterCvAmount,
    audiomaticPower, audiomaticMode, audiomaticTransform, audiomaticInput, audiomaticOutput,
    audiomaticMix, audiomaticOrder,
    synchronousFilterVerbEnabled, synchronousFilterVerbMix, synchronousFilterVerbAmount,
    synchronousFilterVerbDecay, synchronousFilterVerbOrder,
    synchronousResonanceStep01, synchronousResonanceStep02, synchronousResonanceStep03, synchronousResonanceStep04,
    synchronousResonanceStep05, synchronousResonanceStep06, synchronousResonanceStep07, synchronousResonanceStep08,
    synchronousResonanceStep09, synchronousResonanceStep10, synchronousResonanceStep11, synchronousResonanceStep12,
    synchronousResonanceStep13, synchronousResonanceStep14, synchronousResonanceStep15, synchronousResonanceStep16,
    synchronousResonanceStep17, synchronousResonanceStep18, synchronousResonanceStep19, synchronousResonanceStep20,
    synchronousResonanceStep21, synchronousResonanceStep22, synchronousResonanceStep23, synchronousResonanceStep24,
    synchronousResonanceStep25, synchronousResonanceStep26, synchronousResonanceStep27, synchronousResonanceStep28,
    synchronousResonanceStep29, synchronousResonanceStep30, synchronousResonanceStep31, synchronousResonanceStep32,
    convolutionDecay, convolutionHighEq, bvFft,
    echoTime, echoRightTime, echoSync, echoKeepPitch, echoTubeDrive,
    echoEnvelope, echoWobble, echoLfoRate, echoLfoAmount,
    bvCvInput01, bvCvInput02, bvCvInput03, bvCvInput04,
    bvCvInput05, bvCvInput06, bvCvInput07, bvCvInput08,
    bvCvInput09, bvCvInput10, bvCvInput11, bvCvInput12,
    bvCvInput13, bvCvInput14, bvCvInput15, bvCvInput16,
    echoPingPong, echoPingPongPan, echoDriveType,
    echoInputMode, echoTrigger, echoRoll, echoTriggerCvSource, echoDelayCvSource,
    echoRollCvSource, echoDelayCvAmount,
    mixedReturnSource,
    motionFilterAOn, motionFilterAType, motionFilterACutoff, motionFilterARes, motionFilterAMix, motionFilterAOrder,
    motionFilterBOn, motionFilterBType, motionFilterBCutoff, motionFilterBRes, motionFilterBMix, motionFilterBOrder,
    motionShaperOn, motionShaperType, motionShaperDrive, motionShaperMix, motionShaperOrder,
    paramCount
};

struct ParamSpec {
    std::string_view label;
    float initial;
    std::uint8_t steps = 0;
    bool bipolar = false;
    bool hidden = false;
};

inline constexpr std::array<ParamSpec, paramCount> specs {{
    {"Wave A",0,7}, {"Index A",0.16f}, {"Motion A",0.36f,0,true},
    {"Shift A",0.50f,0,true}, {"Octave A",0.50f,8,true}, {"Level A",0.80f}, {"Loop A",0,1},
    {"Wave B",2.f/7,7}, {"Index B",0.39f}, {"Motion B",0.30f,0,true},
    {"Shift B",0.50f,0,true}, {"Octave B",0.50f,8,true}, {"Level B",0.34f}, {"Loop B",1,1},
    {"Filter A",0.20f,5}, {"Cutoff A",0.67f}, {"Resonance A",0.24f},
    {"Filter Env A",0.50f,0,true}, {"Key Track A",0.30f},
    {"Filter B",0,5}, {"Cutoff B",0.75f}, {"Resonance B",0.20f},
    {"Filter Env B",0.50f,0,true}, {"Key Track B",0.30f},
    {"Routing",0,4}, {"Shaper",0,5}, {"Drive",0.25f},
    {"Shaper Position",0,3}, {"Spread",0.20f}, {"Volume",0.68f}, {"Voices",0.47f,15},
    {"Attack A",0.15f}, {"Decay A",0.48f}, {"Sustain A",0.72f}, {"Release A",0.44f},
    {"Attack B",0.16f}, {"Decay B",0.46f}, {"Sustain B",0.66f}, {"Release B",0.44f},
    {"Filter Attack",0.13f}, {"Filter Decay",0.42f}, {"Filter Sustain",0.30f}, {"Filter Release",0.36f},
    {"Curve A",0,31}, {"Rate A",0.36f}, {"Depth A",0.50f,0,true}, {"Target A",1.f/7,7}, {"Sync A",0,1}, {"One Shot A",0,1},
    {"Curve B",2.f/31,31}, {"Rate B",0.45f}, {"Depth B",0.50f,0,true}, {"Target B",3.f/7,7}, {"Sync B",0,1}, {"One Shot B",0,1},
    {"Velocity",0.67f}, {"Wheel Depth",0.5f}, {"Pitch Bend",0.50f,0,true,true}, {"Mod Wheel",0,0,false,true},
    {"Glide",0}, {"Sustain Pedal",0,1,false,true}, {"Scope A",0.5f,2}, {"Scope B",0.5f,2},
    {"Source Bank",0,1}, {"Reference A",0,81}, {"Reference B",0,81},
    {"Osc A Enabled",1,1}, {"Osc B Enabled",1,1},
    {"Semitone A",0.5f,24,true}, {"Semitone B",0.5f,24,true},
    {"Cent A",0.5f,100,true}, {"Cent B",0.5f,100,true},
    {"Mod A Pitch",0.5f,0,true}, {"Mod A Index",0.5f,0,true}, {"Mod A Shift",0.5f,0,true},
    {"Mod B Level",0.5f,0,true}, {"Mod B Filter",0.5f,0,true}, {"Mod B Motion",0.5f,0,true},
    {"Mod B To A",0.5f,0,true},
    {"B Into Filter B",1,1}, {"A Into Filter B",0,1}, {"A Into Shaper",1,1}, {"B Into Shaper",0,1},
    {"Invert Filter Env",0,1}, {"Legato",0,1},
    {"Velocity Attack",0.5f,0,true}, {"Velocity Shift",0.5f,0,true},
    {"Velocity Filter Env",0.5f,0,true}, {"Velocity Modulators",0.5f,0,true}, {"Velocity Scope",0.5f,2},
    {"Wheel Index",0.5f,0,true}, {"Wheel Shift",0.5f,0,true}, {"Wheel Filter",0.5f,0,true},
    {"Wheel Modulators",0.5f,0,true}, {"Wheel Scope",0.5f,2},
    {"Mod A Enabled",1,1}, {"Mod B Enabled",1,1}, {"Filter Envelope Amount",0,0},
    {"Velocity Level A",0.5f,0,true}, {"Velocity Level B",0.5f,0,true}, {"Bend Range",0.0833333333f,24},
    {"Scream Insert",0,2}, {"Damage On",1,1}, {"Damage",56.f/127}, {"Damage Type",4.f/9,9},
    {"Damage P1",1}, {"Damage P2",20.f/127}, {"Cut On",0,1}, {"Cut Low",.5f,0,true},
    {"Cut Mid",.5f,0,true}, {"Cut High",.5f,0,true}, {"Body On",0,1}, {"Body Resonance",.536f},
    {"Body Scale",1}, {"Body Auto",0}, {"Body Type",.25f,4}, {"Scream Master",1},
    {"Chorus Insert",0,1}, {"Chorus Delay",78.f/127}, {"Chorus Feedback",.171875f,0,true},
    {"Chorus Rate",82.f/127}, {"Chorus Modulation",2.f/127}, {"Chorus Sync",1,1}, {"Chorus Send",1,1},
    {"Phaser Insert",0,1}, {"Phaser Freq",54.f/127}, {"Phaser Width",62.f/127},
    {"Phaser Split",100.f/127}, {"Phaser Rate",82.f/127}, {"Phaser Amount",13.f/127},
    {"Phaser Feedback",31.f/127}, {"Phaser Sync",1,1},
    {"Delay Insert",0,2}, {"Delay Sync",1,1}, {"Delay Time",499.f/1999}, {"Delay Steps",0,15},
    {"Delay Triplet",0,1}, {"Delay Feedback",28.f/127}, {"Delay Pan",.5f,0,true}, {"Delay Mix",.25f},
    {"Channel EQ",0,1,false}, {"High Pass",0,1,false}, {"High Pass Freq",.3749001f,0,false},
    {"High Shelf",0,1,false}, {"High Shelf Gain",.5467f,0,false}, {"High Shelf Freq",.5f},
    {"Maximizer",0,1}, {"Limiter Input",.5f,0}, {"Limiter Output",.5f,0},
    {"Soft Clip",0,1}, {"Soft Clip Amount",1,0},
    {"Limiter Attack",0,2}, {"Limiter Release",0,2},
    {"Riddim Mod B Rate",0}, {"Rate Macro On",0,1}, {"Rate Range Start",86.f/127}, {"Rate Range End",107.f/127},
    {"Scream Position",0,15,false,true}, {"Chorus Position",.2f,15,false,true},
    {"Phaser Position",.4f,15,false,true}, {"Delay Position",.6f,15,false,true},
    {"EQ Position",.8f,15,false,true}, {"Maximizer Position",1,15,false,true}, {"Limiter Detector",1,1},
    {"Stereo Imager",0,1}, {"Low Width",0,0,true}, {"High Width",.5f,0,true},
    {"Crossover",54.f/127}, {"Monitor",0,2}, {"Imager Position",0.8f,15,false,true},
    {"MClass EQ 1",0,1}, {"EQ 1 Lo Cut",0,1},
    {"EQ 1 Low Shelf",0,1}, {"EQ 1 Low Shelf Freq",.5f}, {"EQ 1 Low Shelf Gain",.5f,0,true}, {"EQ 1 Low Shelf Q",20.f/127},
    {"EQ 1 Band 1",0,1}, {"EQ 1 Band 1 Freq",.5f}, {"EQ 1 Band 1 Gain",.5f,0,true}, {"EQ 1 Band 1 Q",64.f/127},
    {"EQ 1 Band 2",0,1}, {"EQ 1 Band 2 Freq",.5f}, {"EQ 1 Band 2 Gain",.5f,0,true}, {"EQ 1 Band 2 Q",64.f/127},
    {"EQ 1 High Shelf",0,1}, {"EQ 1 High Shelf Freq",.5f}, {"EQ 1 High Shelf Gain",.5f,0,true}, {"EQ 1 High Shelf Q",20.f/127},
    {"EQ 1 Position",.8f,15,false,true},
    {"MClass EQ 2",0,1}, {"EQ 2 Lo Cut",0,1},
    {"EQ 2 Low Shelf",0,1}, {"EQ 2 Low Shelf Freq",.5f}, {"EQ 2 Low Shelf Gain",.5f,0,true}, {"EQ 2 Low Shelf Q",20.f/127},
    {"EQ 2 Band 1",0,1}, {"EQ 2 Band 1 Freq",.5f}, {"EQ 2 Band 1 Gain",.5f,0,true}, {"EQ 2 Band 1 Q",64.f/127},
    {"EQ 2 Band 2",0,1}, {"EQ 2 Band 2 Freq",.5f}, {"EQ 2 Band 2 Gain",.5f,0,true}, {"EQ 2 Band 2 Q",64.f/127},
    {"EQ 2 High Shelf",0,1}, {"EQ 2 High Shelf Freq",.5f}, {"EQ 2 High Shelf Gain",.5f,0,true}, {"EQ 2 High Shelf Q",20.f/127},
    {"EQ 2 Position",.8f,15,false,true},
    {"MClass EQ 3",0,1}, {"EQ 3 Lo Cut",0,1},
    {"EQ 3 Low Shelf",0,1}, {"EQ 3 Low Shelf Freq",.5f}, {"EQ 3 Low Shelf Gain",.5f,0,true}, {"EQ 3 Low Shelf Q",20.f/127},
    {"EQ 3 Band 1",0,1}, {"EQ 3 Band 1 Freq",.5f}, {"EQ 3 Band 1 Gain",.5f,0,true}, {"EQ 3 Band 1 Q",64.f/127},
    {"EQ 3 Band 2",0,1}, {"EQ 3 Band 2 Freq",.5f}, {"EQ 3 Band 2 Gain",.5f,0,true}, {"EQ 3 Band 2 Q",64.f/127},
    {"EQ 3 High Shelf",0,1}, {"EQ 3 High Shelf Freq",.5f}, {"EQ 3 High Shelf Gain",.5f,0,true}, {"EQ 3 High Shelf Q",20.f/127},
    {"EQ 3 Position",.8f,15,false,true},
    {"MClass EQ 4",0,1}, {"EQ 4 Lo Cut",0,1},
    {"EQ 4 Low Shelf",0,1}, {"EQ 4 Low Shelf Freq",.5f}, {"EQ 4 Low Shelf Gain",.5f,0,true}, {"EQ 4 Low Shelf Q",20.f/127},
    {"EQ 4 Band 1",0,1}, {"EQ 4 Band 1 Freq",.5f}, {"EQ 4 Band 1 Gain",.5f,0,true}, {"EQ 4 Band 1 Q",64.f/127},
    {"EQ 4 Band 2",0,1}, {"EQ 4 Band 2 Freq",.5f}, {"EQ 4 Band 2 Gain",.5f,0,true}, {"EQ 4 Band 2 Q",64.f/127},
    {"EQ 4 High Shelf",0,1}, {"EQ 4 High Shelf Freq",.5f}, {"EQ 4 High Shelf Gain",.5f,0,true}, {"EQ 4 High Shelf Q",20.f/127},
    {"EQ 4 Position",.8f,15,false,true},
    {"MClass EQ 5",0,1}, {"EQ 5 Lo Cut",0,1},
    {"EQ 5 Low Shelf",0,1}, {"EQ 5 Low Shelf Freq",.5f}, {"EQ 5 Low Shelf Gain",.5f,0,true}, {"EQ 5 Low Shelf Q",20.f/127},
    {"EQ 5 Band 1",0,1}, {"EQ 5 Band 1 Freq",.5f}, {"EQ 5 Band 1 Gain",.5f,0,true}, {"EQ 5 Band 1 Q",64.f/127},
    {"EQ 5 Band 2",0,1}, {"EQ 5 Band 2 Freq",.5f}, {"EQ 5 Band 2 Gain",.5f,0,true}, {"EQ 5 Band 2 Q",64.f/127},
    {"EQ 5 High Shelf",0,1}, {"EQ 5 High Shelf Freq",.5f}, {"EQ 5 High Shelf Gain",.5f,0,true}, {"EQ 5 High Shelf Q",20.f/127},
    {"EQ 5 Position",.8f,15,false,true},
    {"RV-7 Insert",0,1}, {"RV-7 Size",.0625f,0,true}, {"RV-7 Damp",.0234375f,0,true},
    {"RV-7 Decay",40.f/127}, {"RV-7 Mix",4.f/127}, {"RV-7 Position",.8f,15,false,true},
    {"RV-7 Algorithm",0,9}, {"UN-16 Unison",0,1}, {"Unison Voices",1,2},
    {"Unison Detune",12.f/127}, {"Unison Mix",8.f/127}, {"Unison Position",.8f,15,false,true},
    {"Sub Level",0}, {"Sub Octave",1.f/3,3},
    {"RV7000 Plate Insert",0,2}, {"Plate Mix",28.f/127}, {"Plate Decay",40.f/127},
    {"Plate HF Damp",82.f/127}, {"Plate Hi EQ",.21875f,0,true}, {"Plate LF Damp",50.f/127}, {"Plate Predelay",0},
    {"Plate Gate",0,1}, {"Plate EQ",0,1}, {"Plate Gate Threshold",8.f/127}, {"Plate Gate Decay Mod",1},
    {"Plate Gate External",0,1,false,true}, {"Plate Gate HPF",32.f/127}, {"Plate Gate Attack",0},
    {"Plate Gate Hold",20.f/127}, {"Plate Gate Release",10.f/127}, {"Plate EQ Low Gain",0,0,true},
    {"Plate EQ Low Freq",78.f/127}, {"Plate EQ Param Gain",.5f,0,true}, {"Plate EQ Param Freq",64.f/127},
    {"Plate EQ Param Q",64.f/127}, {"Plate Position",.8f,15,false,true},
    {"Compressor Insert",0,2}, {"Comp Input",64.f/127}, {"Comp Threshold",92.f/127},
    {"Comp Soft Knee",0,1}, {"Comp Ratio",64.f/127}, {"Comp Sidechain Solo",0,1,false,true},
    {"Comp Attack",0}, {"Comp Release",42.f/127}, {"Comp Adapt",0,1}, {"Comp Output",64.f/127},
    {"Comp Position",.866666667f,15,false,true},
    {"OTT",0,1}, {"OTT Depth",1}, {"OTT Threshold",.5f}, {"OTT Upward",.75f},
    {"OTT Time",.3f}, {"OTT Gain",.5f,0,true}, {"OTT Mix",1},
    {"OTT Input Gain",.5f,0,true}, {"OTT Downward",1},
    {"OTT Low Threshold",.5f,0,true}, {"OTT Low Gain",.5f,0,true}, {"OTT Low Upward",1,1}, {"OTT Low Downward",1,1},
    {"OTT Mid Threshold",.5f,0,true}, {"OTT Mid Gain",.5f,0,true}, {"OTT Mid Upward",1,1}, {"OTT Mid Downward",1,1},
    {"OTT High Threshold",.5f,0,true}, {"OTT High Gain",.5f,0,true}, {"OTT High Upward",1,1}, {"OTT High Downward",1,1},
    {"Chorus 2 Insert",0,1}, {"Chorus 2 Rate",82.f/127}, {"Chorus 2 Delay",78.f/127}, {"Chorus 2 Modulation",2.f/127},
    {"Chorus 2 Feedback",.171875f,0,true}, {"Chorus 2 Send",1,1}, {"Chorus 2 Sync",1,1}, {"Chorus 2 Position",1,15,false,true},
    {"BV512 EQ Insert",0,2}, {"BV512 Bands",1,3}, {"BV512 Shift",.5f,0,true},
    {"BV512 Band 01",1}, {"BV512 Band 02",1}, {"BV512 Band 03",1}, {"BV512 Band 04",1},
    {"BV512 Band 05",1}, {"BV512 Band 06",1}, {"BV512 Band 07",1}, {"BV512 Band 08",1},
    {"BV512 Band 09",1}, {"BV512 Band 10",1}, {"BV512 Band 11",1}, {"BV512 Band 12",1},
    {"BV512 Band 13",1}, {"BV512 Band 14",1}, {"BV512 Band 15",1}, {"BV512 Band 16",1},
    {"BV512 Band 17",1}, {"BV512 Band 18",1}, {"BV512 Band 19",1}, {"BV512 Band 20",1},
    {"BV512 Band 21",1}, {"BV512 Band 22",1}, {"BV512 Band 23",1}, {"BV512 Band 24",1},
    {"BV512 Band 25",1}, {"BV512 Band 26",1}, {"BV512 Band 27",1}, {"BV512 Band 28",1},
    {"BV512 Band 29",1}, {"BV512 Band 30",1}, {"BV512 Band 31",1}, {"BV512 Band 32",1},
    {"BV512 Position",1,15,false,true}, {"Swap Left and Right",0,1}, {"Stereo Swap Position",1,15,false,true},
    {"OTT Crossover",0,2},
    {"D-11 Insert",0,2}, {"D-11 Amount",.5f}, {"D-11 Foldback",.5f}, {"D-11 Position",1,15,false,true},
    {"BV512 Mode",0,1}, {"BV512 HF Emphasis",64.f/127}, {"BV512 Attack",0},
    {"BV512 Decay",30.f/127}, {"BV512 Hold",0,1}, {"BV512 Mix",1}, {"BV512 Output",0,1},
    {"PH-90 Input",0,1},
    {"Sweeper Dry Insert",0,1}, {"Sweeper Volume",.5f}, {"Sweeper Dry Position",1,15,false,true},
    {"COMP-01 Insert",0,2}, {"COMP-01 Ratio",26.f/127}, {"COMP-01 Threshold",14.f/127},
    {"COMP-01 Attack",40.f/127}, {"COMP-01 Release",84.f/127}, {"COMP-01 Position",1,15,false,true},
    {"Room Insert",0,2}, {"Room Mix",24.f/127}, {"Room Decay",17.f/127}, {"Room HF Damp",26.f/127},
    {"Room Hi EQ",.5f,0,true}, {"Room Size",64.f/127}, {"Room Diffusion",1}, {"Room Shape",0,3},
    {"Room ER to Late",64.f/127}, {"Room ER Level",64.f/127}, {"Room Predelay",0},
    {"Room Mod Amount",20.f/127}, {"Room Position",1,15,false,true},
    {"Sweeper Algorithm",0,2}, {"Sweeper Frequency",.31240010261535645f},
    {"Sweeper Frequency CV Trim",.03130006790161133f}, {"Sweeper Frequency CV Source",0,3},
    {"Sweeper Spread",0}, {"Sweeper Feedback",0}, {"Sweeper Wet",0},
    {"Sweeper Polarity",1,1}, {"Sweeper Mute Dry",0,1}, {"Sweeper Stereo Mode",0,1},
    {"Rack Rotary 1",0,127}, {"Rack Rotary 2",0,127}, {"Rack Rotary 3",0,127}, {"Rack Rotary 4",0,127},
    {"Rack Switch 1",0,1}, {"Rack Switch 2",0,1},
    {"Rack Route 1",0,0,false,true}, {"Rack Range 1 Start",0,0,false,true}, {"Rack Range 1 End",0,0,false,true},
    {"Rack Route 2",0,0,false,true}, {"Rack Range 2 Start",0,0,false,true}, {"Rack Range 2 End",0,0,false,true},
    {"Rack Route 3",0,0,false,true}, {"Rack Range 3 Start",0,0,false,true}, {"Rack Range 3 End",0,0,false,true},
    {"Rack Route 4",0,0,false,true}, {"Rack Range 4 Start",0,0,false,true}, {"Rack Range 4 End",0,0,false,true},
    {"Rack Route 5",0,0,false,true}, {"Rack Range 5 Start",0,0,false,true}, {"Rack Range 5 End",0,0,false,true},
    {"Rack Route 6",0,0,false,true}, {"Rack Range 6 Start",0,0,false,true}, {"Rack Range 6 End",0,0,false,true},
    {"Rack Route 7",0,0,false,true}, {"Rack Range 7 Start",0,0,false,true}, {"Rack Range 7 End",0,0,false,true},
    {"Rack Route 8",0,0,false,true}, {"Rack Range 8 Start",0,0,false,true}, {"Rack Range 8 End",0,0,false,true},
    {"Rack Route 9",0,0,false,true}, {"Rack Range 9 Start",0,0,false,true}, {"Rack Range 9 End",0,0,false,true},
    {"Rack Route 10",0,0,false,true}, {"Rack Range 10 Start",0,0,false,true}, {"Rack Range 10 End",0,0,false,true},
    {"Rack Route 11",0,0,false,true}, {"Rack Range 11 Start",0,0,false,true}, {"Rack Range 11 End",0,0,false,true},
    {"Convolution Insert",0,2}, {"Convolution Mix",34.f/127}, {"Convolution Response",0,2},
    {"Convolution Position",1,15,false,true},
    {"Sweeper Bandwidth",.5f}, {"Sweeper Phaser Stages",.02f,100}, {"Sweeper LFO Wave",0,1},
    {"Sweeper LFO Rate",.5f}, {"Sweeper LFO Frequency Depth",.5f,0,true},
    {"Sweeper Envelope Rate",.5f}, {"Sweeper Envelope Frequency Depth",.5f,0,true},
    {"Sweeper Curve Point 1",0,0,false,true}, {"Sweeper Curve Point 2",0,0,false,true},
    {"Sweeper Curve Point 3",0,0,false,true}, {"Sweeper Curve Point 4",0,0,false,true},
    {"Sweeper Curve Point 5",0,0,false,true},
    {"Quartet Insert",0,2}, {"Quartet Delay",.14059996604919434f}, {"Quartet Depth",.09380006790161133f},
    {"Quartet Rate",0}, {"Quartet Feedback",.5625f}, {"Quartet Width",1}, {"Quartet Mix",.6094000339508057f},
    {"Quartet Input",0,1}, {"Quartet Position",1,15,false,true},
    {"Synchronous Delay Insert",0,1}, {"Synchronous Delay Amount",.9370079040527344f},
    {"Synchronous Delay Position",1,15,false,true}, {"Synchronous Delay Feedback",.10940003395080566f},
    {"Synchronous Delay Division",6.f/15,15}, {"Synchronous Master Level",.5936999320983887f},
    {"Echo Insert",0,2}, {"Echo Position",1,15,false,true}, {"Echo Dry/Wet",13.f/127,127},
    {"Echo Feedback",34.f/127,127}, {"Echo Right Feedback Offset",12.f/127,127,true},
    {"Echo Diffusion",1,1}, {"Echo Diffusion Spread",0,127}, {"Echo Diffusion Amount",12.f/127,127},
    {"Echo Drive",46.f/127,127}, {"Echo Filter",1,1}, {"Echo Filter Frequency",54.f/127,127},
    {"Echo Filter Resonance",21.f/127,127}, {"Echo Ducking",60.f/127,127},
    {"Echo Filter CV Source",0,3}, {"Echo Filter CV Amount",1,127},
    {"Audiomatic Insert",0,2}, {"Audiomatic Mode",0,1}, {"Audiomatic Transform",.5f},
    {"Audiomatic Input Gain",.5f}, {"Audiomatic Volume",.5f}, {"Audiomatic Mix",1},
    {"Audiomatic Position",1,15,false,true},
    {"Synchronous Filter and Reverb Insert",0,1}, {"Synchronous Dry/Wet",1},
    {"Synchronous Reverb Amount",0}, {"Synchronous Reverb Decay",0},
    {"Synchronous Filter and Reverb Position",1,15,false,true},
    {"Synchronous Resonance Step 1",0,255,false,true}, {"Synchronous Resonance Step 2",0,255,false,true},
    {"Synchronous Resonance Step 3",0,255,false,true}, {"Synchronous Resonance Step 4",0,255,false,true},
    {"Synchronous Resonance Step 5",0,255,false,true}, {"Synchronous Resonance Step 6",0,255,false,true},
    {"Synchronous Resonance Step 7",0,255,false,true}, {"Synchronous Resonance Step 8",0,255,false,true},
    {"Synchronous Resonance Step 9",0,255,false,true}, {"Synchronous Resonance Step 10",0,255,false,true},
    {"Synchronous Resonance Step 11",0,255,false,true}, {"Synchronous Resonance Step 12",0,255,false,true},
    {"Synchronous Resonance Step 13",0,255,false,true}, {"Synchronous Resonance Step 14",0,255,false,true},
    {"Synchronous Resonance Step 15",0,255,false,true}, {"Synchronous Resonance Step 16",0,255,false,true},
    {"Synchronous Resonance Step 17",0,255,false,true}, {"Synchronous Resonance Step 18",0,255,false,true},
    {"Synchronous Resonance Step 19",0,255,false,true}, {"Synchronous Resonance Step 20",0,255,false,true},
    {"Synchronous Resonance Step 21",0,255,false,true}, {"Synchronous Resonance Step 22",0,255,false,true},
    {"Synchronous Resonance Step 23",0,255,false,true}, {"Synchronous Resonance Step 24",0,255,false,true},
    {"Synchronous Resonance Step 25",0,255,false,true}, {"Synchronous Resonance Step 26",0,255,false,true},
    {"Synchronous Resonance Step 27",0,255,false,true}, {"Synchronous Resonance Step 28",0,255,false,true},
    {"Synchronous Resonance Step 29",0,255,false,true}, {"Synchronous Resonance Step 30",0,255,false,true},
    {"Synchronous Resonance Step 31",0,255,false,true}, {"Synchronous Resonance Step 32",0,255,false,true},
    {"Convolution Decay",47.f/127,127}, {"Convolution Hi EQ",34.f/63,0,true},
    {"BV512 FFT",0,1},
    {"Echo Delay Time",0,127}, {"Echo Right Time Offset",64.f/127,127,true},
    {"Echo Tempo Sync",0,1}, {"Echo Keep Pitch",0,1}, {"Echo Tube Drive",0,1},
    {"Echo Envelope",64.f/127,127,true}, {"Echo Wobble",0,127},
    {"Echo LFO Rate",29.f/127,127}, {"Echo LFO Amount",0,127},
    {"BV512 CV Input 1",0,16,false,true}, {"BV512 CV Input 2",0,16,false,true},
    {"BV512 CV Input 3",0,16,false,true}, {"BV512 CV Input 4",0,16,false,true},
    {"BV512 CV Input 5",0,16,false,true}, {"BV512 CV Input 6",0,16,false,true},
    {"BV512 CV Input 7",0,16,false,true}, {"BV512 CV Input 8",0,16,false,true},
    {"BV512 CV Input 9",0,16,false,true}, {"BV512 CV Input 10",0,16,false,true},
    {"BV512 CV Input 11",0,16,false,true}, {"BV512 CV Input 12",0,16,false,true},
    {"BV512 CV Input 13",0,16,false,true}, {"BV512 CV Input 14",0,16,false,true},
    {"BV512 CV Input 15",0,16,false,true}, {"BV512 CV Input 16",0,16,false,true},
    {"Echo Ping-Pong",0,1}, {"Echo Ping-Pong Pan",64.f/127,127,true},
    {"Echo Drive Type",0,4},
    {"Echo Input Mode",0,2}, {"Echo Trigger",0,1}, {"Echo Roll",0,127},
    {"Echo Trigger CV",0,3}, {"Echo Delay CV",0,3}, {"Echo Roll CV",0,3},
    {"Echo Delay CV Trim",1,127},
    {"Combinator Mixed Return Source",0,7,false,true},
    {"Filter A",0,1}, {"Type",0,4}, {"Cutoff",.67f}, {"Resonance",.25f}, {"Mix",1}, {"Filter A order",0},
    {"Filter B",0,1}, {"Type",0,4}, {"Cutoff",.75f}, {"Resonance",.25f}, {"Mix",1}, {"Filter B order",0},
    {"Shaper",0,1}, {"Type",0,4}, {"Drive",.25f}, {"Mix",1}, {"Shaper order",0},
}};

struct OttBandParameters { Param threshold, gain, up, down; };
inline constexpr std::array ottBands {
    OttBandParameters{ottLowThreshold,ottLowGain,ottLowUp,ottLowDown},
    OttBandParameters{ottMidThreshold,ottMidGain,ottMidUp,ottMidDown},
    OttBandParameters{ottHighThreshold,ottHighGain,ottHighUp,ottHighDown}
};

using Parameters = std::array<float, paramCount>;

inline constexpr auto initialParameters()
{
    Parameters values {};
    for (std::size_t i = 0; i < values.size(); ++i)
        values[i] = specs[i].initial;
    return values;
}

inline float normalise(std::size_t id, double value)
{
    if (!std::isfinite(value))
        return specs[id].initial;
    const float n = std::clamp(static_cast<float>(value), 0.f, 1.f);
    const auto count = specs[id].steps;
    return count ? std::round(n * count) / count : n;
}

inline int choice(const Parameters& parameters, Param id)
{
    return static_cast<int>(std::round(parameters[id] * specs[id].steps));
}

// Keep the existing normalized Bypass and On endpoints for saved host automation.
enum class ScreamPower { bypass, off, on };

inline constexpr auto orderedInserts(const Parameters& parameters)
{
    std::array order {orderScream,orderChorus,orderPhaser,orderDelay,orderEq,orderImager,orderLimit,
        mEq1Order,mEq2Order,mEq3Order,mEq4Order,mEq5Order,rv7Order,unisonOrder,rvPlateOrder,mCompOrder,
        chorus2Order,bvOrder,stereoSwapOrder,d11Order,sweeperDryOrder,comp01Order,roomOrder,convolutionOrder,quartetOrder,
        synchronousDelayOrder,echoOrder,audiomaticOrder,synchronousFilterVerbOrder,
        motionFilterAOrder,motionFilterBOrder,motionShaperOrder};
    std::sort(order.begin(),order.end(),[&](Param a, Param b) {
        return parameters[a] == parameters[b] ? a < b : parameters[a] < parameters[b];
    });
    return order;
}

inline constexpr bool routesToOscillator(int scope, int oscillator)
{
    return scope == 1 || scope == (oscillator == 0 ? 2 : 0);
}

inline constexpr std::array<std::wstring_view, 8> waveNames {
    L"Pulse Width", L"Carbon Saw", L"Hollow Formant", L"Soft Bell",
    L"Wire Bass", L"Glass Reeds", L"Vowel Stack", L"Metal Loop"
};
inline constexpr std::array<std::wstring_view, 6> filterNames {
    L"Bypass", L"Low-pass", L"Band-pass", L"Comb +", L"Comb -", L"AM"
};
inline constexpr std::array<std::wstring_view, 6> shaperNames {
    L"Bypass", L"Sine", L"Saturation", L"Clip", L"Quantize", L"Noise"
};
inline constexpr std::array<std::wstring_view, 5> routeNames {
    L"Split", L"A then B", L"B then A", L"Parallel", L"B into A"
};
inline constexpr std::array<std::wstring_view, 8> targetNames {
    L"Pitch", L"Index", L"Shift", L"Motion", L"Level", L"Filter", L"Pan", L"Other Mod"
};
inline constexpr std::array<std::wstring_view, 32> lfoNames {
    L"Sine", L"Triangle", L"Rise", L"Fall", L"Square", L"Harmonic", L"Skew", L"Damped",
    L"Chirp", L"Curved Tri", L"Late Rise", L"Fast Fall", L"Narrow", L"Sidebands", L"Fade", L"Ripple",
    L"Rise 8", L"Fall 8", L"Tri 8", L"Decay 8", L"Skip 3/8", L"Skip 5/8", L"Accents 8", L"Broken 8",
    L"Rise 16", L"Fall 16", L"Tri 16", L"Decay 16", L"Skip 3/16", L"Skip 5/16", L"Broken 16", L"Accents 16"
};
} // namespace relay
