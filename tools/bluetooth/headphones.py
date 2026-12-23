#!/usr/bin/env python3
"""Bluetooth headphones for the test suite: a Classic (BR/EDR) audio sink.

They run on Bumble as a controller of RootCanal of their own, as the mouse does (mouse.py), so the
guest finds them by inquiry, pairs with them by secure simple pairing and reaches them over a
simulated radio. No real headphones' data is behind them: a class of device and an extended inquiry
response that say headphones, an SDP record for an A2DP sink, and endpoints that take AAC and SBC and
report their delay. They have buttons and keep a volume, through AVRCP. They pair as Just Works,
having neither a display nor keys.

The suite steers them over TCP, one command a line, each answered by one line starting "ok" or
"error":

    state                  connected, encrypted and bonded, as 0 or 1
    sleep                  disconnects, and answers neither inquiry nor a connection
    wake                   connects to the host they are bonded to, as headphones switched on do, or
                           waits to be found and paired with when there is none
    unbond                 forgets the host
    stream                 the audio stream: none, configured, open or streaming, and aac, sbc or none;
                           then, since the last "listen", the samples heard, those in frames with sound in
                           them, the packets that went missing, and the frames that were not as they
                           should be: 48 kHz joint stereo at bitpool 51, or AAC-LC in 48 kHz stereo
    listen                 counts from zero
    lead on|off            sets the stream up themselves, as SBC, when they next connect to the host, as
                           some headphones do, rather than leaving it to the host
    refuse on|off          refuses to be configured for AAC, though they offer it
    remote                 the volume they keep, from 0 to 127, and whether the host last said that
                           something is playing or paused
    press BUTTON           presses play, pause, next, previous, volume-up or volume-down
    volume N               changes their volume, as their own control does
    close                  ends the stream and keeps the connection

    tools/bluetooth/headphones.py --controller tcp-client:127.0.0.1:PORT --control PORT

tools/run.py starts it in test mode and passes the control port to the suite.
"""

from __future__ import annotations

import argparse
import asyncio
import logging
import struct
import sys

from bumble import a2dp, avc, avdtp, avrcp, codecs, hci, keys
from bumble.core import AdvertisingData, PhysicalTransport
from bumble.device import Connection, Device, DeviceConfiguration
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.rtp import MediaPacket
from bumble.transport import open_transport

NAME = "Test Headphones"

# Rendering and audio services, the audio/video major class, headphones.
CLASS_OF_DEVICE = 0x240418
AUDIO_SINK = 0x110B
SINK_RECORD = 0x00010001
TARGET_RECORD = 0x00010002
CONTROLLER_RECORD = 0x00010003

# The volume they are switched on with, of 127.
VOLUME = 50

Button = avc.PassThroughFrame.OperationId
BUTTONS = {
    "play": Button.PLAY,
    "pause": Button.PAUSE,
    "next": Button.FORWARD,
    "previous": Button.BACKWARD,
    "volume-up": Button.VOLUME_UP,
    "volume-down": Button.VOLUME_DOWN,
}

# What they say sound takes to be heard once it arrives, in tenths of a millisecond.
DELAY = 1800

# An SBC frame's first bytes: the sync word, then 48 kHz, 16 blocks, joint stereo, loudness and 8 subbands, then the
# bitpool; and the bytes it takes and the samples it carries.
SBC_HEADER = bytes([0x9C, 0xFD, 51])
SBC_FRAME = 115
SBC_SAMPLES = 128

# The samples an AAC frame carries.
AAC_SAMPLES = 1024


class Sound:
    """What the stream carried since it was last asked to count from zero."""

    def __init__(self) -> None:
        self.samples = 0
        self.sounding = 0
        self.missing = 0
        self.wrong = 0
        self.sequence: int | None = None

    def arrived(self, packet: MediaPacket) -> None:
        if self.sequence is not None:
            self.missing += (packet.sequence_number - self.sequence - 1) & 0xFFFF
        self.sequence = packet.sequence_number

    def sbc(self, packet: MediaPacket) -> None:
        self.arrived(packet)
        frames = packet.payload[1:]
        if len(frames) != (packet.payload[0] & 15) * SBC_FRAME:
            self.wrong += 1
            return
        for at in range(0, len(frames), SBC_FRAME):
            frame = frames[at : at + SBC_FRAME]
            self.samples += SBC_SAMPLES
            if frame[:3] != SBC_HEADER:
                self.wrong += 1
            # The scale factors after the header and the joint stereo flags are all zero for silence.
            elif any(frame[5:13]):
                self.sounding += SBC_SAMPLES

    def aac(self, packet: MediaPacket) -> None:
        self.arrived(packet)
        self.samples += AAC_SAMPLES
        try:
            element = codecs.AacAudioRtpPacket.from_bytes(packet.payload).audio_mux_element
        except Exception as error:
            logging.warning("an AAC packet could not be read: %r", error)
            self.wrong += 1
            return
        config = element.stream_mux_config.audio_specific_config
        bits = codecs.BitReader(element.payload)
        pair = bits.read(3) == 1
        described = (config.audio_object_type, config.sampling_frequency, config.channel_configuration)
        if described != (2, 48000, 2) or not pair:
            self.wrong += 1
            return
        if self.coded(bits):
            self.sounding += AAC_SAMPLES

    @staticmethod
    def coded(bits: codecs.BitReader) -> bool:
        """Whether a channel pair has any sound in its first channel, from after the element's kind."""
        bits.read(4)
        common = bits.read(1)
        if not common:
            bits.read(8)
        # A reserved bit, then the window's sequence, of which eight short ones are for a sudden sound; its shape, how
        # many bands it has, and whether they are predicted, which AAC-LC's never are.
        bits.read(1)
        if bits.read(2) == 2:
            return True
        bits.read(1)
        bands = bits.read(6)
        bits.read(1)
        if common:
            if bits.read(2) == 1:
                for _ in range(bands):
                    bits.read(1)
            bits.read(8)
        # The sections the bands are in, each with its codebook, of which zero codes nothing, and its length.
        while bands > 0:
            if bits.read(4):
                return True
            length = 31
            while length == 31:
                length = bits.read(5)
                bands -= length
        return False


class Remote(avrcp.Delegate):
    """The volume the headphones keep, and what they were told of what plays."""

    def __init__(self) -> None:
        super().__init__([avrcp.EventId.VOLUME_CHANGED])
        self.volume = VOLUME
        self.playing = "unknown"


class Headphones:
    def __init__(self, device: Device) -> None:
        self.device = device
        self.connection: Connection | None = None
        self.host: hci.Address | None = None
        device.sdp_service_records = {
            SINK_RECORD: a2dp.make_audio_sink_service_sdp_records(SINK_RECORD),
            TARGET_RECORD: avrcp.TargetServiceSdpRecord(TARGET_RECORD).to_service_attributes(),
            CONTROLLER_RECORD: avrcp.ControllerServiceSdpRecord(CONTROLLER_RECORD).to_service_attributes(),
        }
        device.inquiry_response = bytes(
            AdvertisingData(
                [
                    (AdvertisingData.COMPLETE_LOCAL_NAME, NAME.encode()),
                    (AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS, struct.pack("<H", AUDIO_SINK)),
                ]
            )
        )
        device.pairing_config_factory = lambda connection: PairingConfig(
            sc=True,
            mitm=False,
            bonding=True,
            delegate=PairingDelegate(io_capability=PairingDelegate.IoCapability.NO_OUTPUT_NO_INPUT),
        )
        device.on("connection", self.connected)
        self.sound = Sound()
        self.sinks: dict[str, avdtp.LocalSink] = {}
        self.lead = False
        self.refuse = False
        self.listener = avdtp.Listener.for_device(device)
        self.listener.on("connection", self.offer)
        self.remote = Remote()
        self.buttons = avrcp.Protocol(self.remote)
        self.buttons.on("start", lambda: asyncio.create_task(self.watch()))
        self.buttons.listen(device)

    def offer(self, protocol: avdtp.Protocol) -> None:
        """The endpoints, for a signaling channel that opened: SBC's first, so the host has to look for AAC's."""
        sbc = a2dp.SbcMediaCodecInformation
        aac = a2dp.AacMediaCodecInformation
        self.sinks = {
            "sbc": protocol.add_sink(
                avdtp.MediaCodecCapabilities(
                    media_type=avdtp.AVDTP_AUDIO_MEDIA_TYPE,
                    media_codec_type=a2dp.CodecType.SBC,
                    media_codec_information=sbc(
                        sampling_frequency=sbc.SamplingFrequency.SF_44100 | sbc.SamplingFrequency.SF_48000,
                        channel_mode=sbc.ChannelMode(15),
                        block_length=sbc.BlockLength(15),
                        subbands=sbc.Subbands(3),
                        allocation_method=sbc.AllocationMethod(3),
                        minimum_bitpool_value=2,
                        maximum_bitpool_value=53,
                    ),
                )
            ),
            "aac": protocol.add_sink(
                avdtp.MediaCodecCapabilities(
                    media_type=avdtp.AVDTP_AUDIO_MEDIA_TYPE,
                    media_codec_type=a2dp.CodecType.MPEG_2_4_AAC,
                    media_codec_information=aac(
                        object_type=aac.ObjectType.MPEG_2_AAC_LC,
                        sampling_frequency=aac.SamplingFrequency.SF_44100 | aac.SamplingFrequency.SF_48000,
                        channels=aac.Channels.MONO | aac.Channels.STEREO,
                        vbr=1,
                        bitrate=320000,
                    ),
                )
            ),
        }
        for codec, sink in self.sinks.items():
            sink.capabilities.append(avdtp.ServiceCapabilities(avdtp.AVDTP_DELAY_REPORTING_SERVICE_CATEGORY))
            sink.on("rtp_packet", lambda packet, codec=codec: getattr(self.sound, codec)(packet))
            sink.on("open", lambda sink=sink: asyncio.create_task(self.report(protocol, sink)))
        configured = self.sinks["aac"].on_set_configuration_command

        async def configure(configuration):
            if self.refuse:
                return avdtp.Set_Configuration_Reject(error_code=avdtp.AVDTP_UNSUPPORTED_CONFIGURATION_ERROR)
            return await configured(configuration)

        self.sinks["aac"].on_set_configuration_command = configure

    async def report(self, protocol: avdtp.Protocol, sink: avdtp.LocalSink) -> None:
        if sink.stream:
            await protocol.send_command(avdtp.DelayReport_Command(sink.stream.remote_endpoint.seid, DELAY))

    def connected(self, connection: Connection) -> None:
        self.connection = connection
        self.host = connection.peer_address
        connection.on("disconnection", lambda reason: self.disconnected())

    def disconnected(self) -> None:
        self.connection = None
        self.sinks = {}

    async def watch(self) -> None:
        self.remote.playing = "unknown"
        try:
            async for status in self.buttons.monitor_playback_status():
                self.remote.playing = status.name.lower()
        except Exception as error:
            logging.warning("the host stopped saying what plays: %r", error)

    def streaming(self) -> tuple[str, str]:
        """The state of the stream, and its codec."""
        for codec, sink in self.sinks.items():
            if sink.in_use:
                return sink.stream.state.name.lower(), codec
        return "none", "none"

    async def bonded(self) -> bool:
        return bool(self.device.keystore and await self.device.keystore.get_all())

    async def listen(self, on: bool) -> None:
        await self.device.set_discoverable(on)
        await self.device.set_connectable(on)

    async def reconnect(self) -> None:
        connection = await self.device.connect(self.host, transport=PhysicalTransport.BR_EDR)
        await connection.authenticate()
        await connection.encrypt()
        if self.lead:
            await self.set_up(connection)

    async def set_up(self, connection: Connection) -> None:
        """Sets the stream up from this side: the host's endpoint for SBC, configured to play here."""
        protocol = await avdtp.Protocol.connect(connection, (1, 3))
        self.listener.set_server(connection, protocol)
        self.offer(protocol)
        for source in await protocol.discover_remote_endpoints():
            offered = await protocol.get_capabilities(source.seid)
            if any(getattr(can, "media_codec_type", None) == a2dp.CodecType.SBC for can in offered.capabilities):
                break
        sink = self.sinks["sbc"]
        codec = a2dp.SbcMediaCodecInformation
        configuration = [
            avdtp.ServiceCapabilities(avdtp.AVDTP_MEDIA_TRANSPORT_SERVICE_CATEGORY),
            avdtp.MediaCodecCapabilities(
                media_type=avdtp.AVDTP_AUDIO_MEDIA_TYPE,
                media_codec_type=a2dp.CodecType.SBC,
                media_codec_information=codec(
                    sampling_frequency=codec.SamplingFrequency.SF_48000,
                    channel_mode=codec.ChannelMode.JOINT_STEREO,
                    block_length=codec.BlockLength.BL_16,
                    subbands=codec.Subbands.S_8,
                    allocation_method=codec.AllocationMethod.LOUDNESS,
                    minimum_bitpool_value=2,
                    maximum_bitpool_value=51,
                ),
            ),
            avdtp.ServiceCapabilities(avdtp.AVDTP_DELAY_REPORTING_SERVICE_CATEGORY),
        ]
        sink.stream = avdtp.Stream(protocol, sink, source)
        await source.set_configuration(sink.seid, configuration)
        sink.stream.change_state(avdtp.State.CONFIGURED)
        await sink.stream.open()
        # Bumble hands a channel's packets to the endpoint only when the other side opened it.
        sink.stream.rtp_channel.sink = sink.on_avdtp_packet
        await self.report(protocol, sink)

    async def command(self, line: str) -> str:
        words = line.split()
        if words == ["state"]:
            encrypted = bool(self.connection and self.connection.encryption)
            return (
                f"ok connected={int(self.connection is not None)} encrypted={int(encrypted)}"
                f" bonded={int(await self.bonded())}"
            )
        if words == ["sleep"]:
            await self.listen(False)
            if self.connection:
                await self.connection.disconnect()
            return "ok"
        if words == ["wake"]:
            if self.connection:
                return "ok"
            await self.listen(True)
            if self.host is not None and await self.bonded():
                await asyncio.wait_for(self.reconnect(), 20)
            return "ok"
        if words == ["unbond"]:
            await self.device.keystore.delete_all()
            return "ok"
        if words == ["stream"]:
            sound = self.sound
            state, codec = self.streaming()
            return (
                f"ok {state} {codec} samples={sound.samples} sounding={sound.sounding}"
                f" missing={sound.missing} wrong={sound.wrong}"
            )
        if words == ["listen"]:
            self.sound = Sound()
            return "ok"
        if words in (["lead", "on"], ["lead", "off"]):
            self.lead = words[1] == "on"
            return "ok"
        if words in (["refuse", "on"], ["refuse", "off"]):
            self.refuse = words[1] == "on"
            return "ok"
        if words == ["remote"]:
            return f"ok volume={self.remote.volume} playing={self.remote.playing}"
        if len(words) == 2 and words[0] == "press":
            await self.buttons.send_key_event(BUTTONS[words[1]], True)
            await self.buttons.send_key_event(BUTTONS[words[1]], False)
            return "ok"
        if len(words) == 2 and words[0] == "volume":
            self.remote.volume = int(words[1])
            self.buttons.notify_volume_changed(self.remote.volume)
            return "ok"
        if words == ["close"]:
            await self.sinks[self.streaming()[1]].stream.close()
            return "ok"
        return "error unknown command"

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            while line := await reader.readline():
                try:
                    answer = await self.command(line.decode(errors="replace"))
                except Exception as error:
                    answer = f"error {type(error).__name__} {error}"
                writer.write((answer + "\n").encode())
                await writer.drain()
        finally:
            writer.close()


async def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--controller", required=True, help="the HCI transport, as Bumble names one")
    parser.add_argument("--control", type=int, default=0, help="the TCP port the suite steers it on; 0 picks one")
    options = parser.parse_args()

    logging.basicConfig(level=logging.WARNING)
    async with await open_transport(options.controller) as transport:
        config = DeviceConfiguration()
        config.name = NAME
        config.class_of_device = CLASS_OF_DEVICE
        config.classic_enabled = True
        config.le_enabled = False
        device = Device.from_config_with_hci(config, transport.source, transport.sink)
        device.keystore = keys.MemoryKeyStore()
        headphones = Headphones(device)
        await device.power_on()
        await headphones.listen(True)

        server = await asyncio.start_server(headphones.serve, "127.0.0.1", options.control)
        port = server.sockets[0].getsockname()[1]
        print(f"ready {port}", flush=True)
        async with server:
            await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
