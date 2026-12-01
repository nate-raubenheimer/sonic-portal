// Tiny AU host, the stand-in for Logic on Apple Silicon: with --oop, AUv2 effects load via
// AUAudioUnit.instantiate(.loadOutOfProcess), which runs them inside Apple's AUHostingService.
// verify/auhost/run.sh builds and drives it. Each unit renders at 48 kHz with 512-frame blocks.
// usage: auhost [--oop] [--seconds N] [--render] [--codes MANU:MASTER:TRACK] spec...
//   spec = m            -> the master effect (default codes: the M0 probe in prototypes/probe-plugin,
//                          SPrt:Spm0:Spt0; run.sh passes the shipping codes Sonp:Mstr:Trck)
//          t:<name>     -> the track effect, contextName = <name>
// The plug-ins log their own lifecycle. verify/checks.py auhost reads those logs, not this output.
import AVFoundation
import AudioToolbox
import Foundation

func fourcc(_ s: String) -> OSType { s.utf8.reduce(0) { ($0 << 8) | OSType($1) } }

var oop = false, seconds = 10.0, render = false
var codes = ["SPrt", "Spm0", "Spt0"]
var specs: [String] = []
var it = CommandLine.arguments.dropFirst().makeIterator()
while let a = it.next() {
    switch a {
    case "--oop": oop = true
    case "--seconds": seconds = Double(it.next()!)!
    case "--render": render = true
    case "--codes": codes = it.next()!.split(separator: ":").map(String.init)
    default: specs.append(a)
    }
}

let sr = 48000.0, frames: AUAudioFrameCount = 512
let format = AVAudioFormat(standardFormatWithSampleRate: sr, channels: 2)!
var units: [AUAudioUnit] = []

for spec in specs {
    let isMaster = spec == "m"
    let desc = AudioComponentDescription(componentType: kAudioUnitType_Effect,
                                         componentSubType: fourcc(isMaster ? codes[1] : codes[2]),
                                         componentManufacturer: fourcc(codes[0]), componentFlags: 0, componentFlagsMask: 0)
    var result: AUAudioUnit?
    var done = false
    AUAudioUnit.instantiate(with: desc, options: oop ? [.loadOutOfProcess] : []) { au, err in
        if let err = err { print("instantiate error \(spec): \(err)") }
        result = au
        done = true
    }
    while !done { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
    guard let au = result else { continue }
    if spec.hasPrefix("t:") { au.contextName = String(spec.dropFirst(2)) }
    if isMaster { au.contextName = "Stereo Out" } // the name Logic gives its master channel strip
    do {
        try au.inputBusses[0].setFormat(format)
        try au.outputBusses[0].setFormat(format)
        au.maximumFramesToRender = frames
        // host transport: 120 bpm 4/4, playing, cycling over beats 4..12
        var beat = 0.0
        au.musicalContextBlock = { tempo, num, den, beatPos, sampleOffset, downbeat in
            tempo?.pointee = 120; num?.pointee = 4; den?.pointee = 4
            beatPos?.pointee = beat; sampleOffset?.pointee = 0; downbeat?.pointee = floor(beat / 4) * 4
            return true
        }
        au.transportStateBlock = { flags, samplePos, cycleStart, cycleEnd in
            flags?.pointee = [.changed, .moving, .cycling]
            samplePos?.pointee = beat * 0.5 * sr; cycleStart?.pointee = 4; cycleEnd?.pointee = 12
            return true
        }
        try au.allocateRenderResources()
        units.append(au)
        print("loaded \(spec) oop=\(oop) component=\(au.componentName ?? "?")")
        if render {
            let rb = au.renderBlock
            let buf = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: frames)!
            buf.frameLength = frames
            Thread.detachNewThread {
                var ts = AudioTimeStamp()
                ts.mFlags = .sampleTimeValid
                let end = Date().addingTimeInterval(seconds)
                while Date() < end {
                    var flags = AudioUnitRenderActionFlags()
                    let pull: AURenderPullInputBlock = { _, _, _, _, abl in
                        let l = UnsafeMutableAudioBufferListPointer(abl)
                        for b in l { memset(b.mData, 0, Int(b.mDataByteSize)) }
                        return noErr
                    }
                    _ = rb(&flags, &ts, frames, 0, buf.mutableAudioBufferList, pull)
                    ts.mSampleTime += Double(frames)
                    beat += Double(frames) / sr * 2 // 120 bpm is 2 beats per second
                    if beat >= 12 { beat = 4 }
                    usleep(UInt32(Double(frames) / sr * 1_000_000)) // pace the blocks at real time, as a host would
                }
            }
        }
    } catch { print("setup error \(spec): \(error)") }
}

RunLoop.main.run(until: Date().addingTimeInterval(seconds))
for au in units { au.deallocateRenderResources() }
units.removeAll()
RunLoop.main.run(until: Date().addingTimeInterval(1.0))
print("exit")
