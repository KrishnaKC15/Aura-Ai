"""
AURA SERVER CONFIGURATION

USER MUST SET THESE BEFORE RUNNING:
-----------------------------------
- Ensure Ollama is installed & model available
- Ensure `ffmpeg.exe` and `ffprobe.exe` are present
- Place music files under: aura_firmware/aura_brain/assets/songs/
"""

import asyncio
import logging
import os
import re
import uuid
import random
import glob
import edge_tts
from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.responses import HTMLResponse
from starlette.websockets import WebSocketState
from pydub import AudioSegment
from faster_whisper import WhisperModel
import ollama

# ==========================================
# CONFIGURATION
# ==========================================
VOICE = "en-US-AriaNeural"  # Change this to any Microsoft Edge TTS voice if needed
SAMPLE_RATE = 16000 
INPUT_CHANNELS = 2
OUTPUT_CHANNELS = 1
SILENCE_THRESHOLD = 500 
SILENCE_DURATION_FRAMES = 60 

# 🔴 ENSURE THIS PATH IS CORRECT
MUSIC_BASE_DIR = os.path.join(os.path.dirname(__file__), "assets", "songs")

# Wake words list
WAKE_WORDS = ["aura", "ora", "hey aura", "hey ora", "ok aura", "ok ora", "order"]

SYSTEM_PROMPT = (
    "You are Aura, a witty AI roommate. "
    "SMART HOME: {{LIGHT_ON}}, {{LIGHT_OFF}}, {{FAN_ON}}, {{FAN_OFF}}. "
    "MUSIC: {{PLAY_RAP}}, {{PLAY_ITEM}}, {{PLAY_RELAX}}, {{PLAY_TRAVEL}}, {{PLAY_RANDOM}}. "
    "STOP MUSIC: {{STOP_MUSIC}}. "
    "If user asks for music, you MUST output the tag. "
    "Keep responses conversational and concise."
)

app = FastAPI()
logging.basicConfig(level=logging.INFO)
logger = logging.getLogger("AuraFixed")

# 1. EARS
logger.info("📥 Loading Whisper...")
stt_model = WhisperModel("small.en", device="cpu", compute_type="int8")
logger.info("✅ Ears Ready!")

# 2. CONVERTER
AudioSegment.converter = os.path.abspath("ffmpeg.exe")
AudioSegment.ffprobe = os.path.abspath("ffprobe.exe")

# 3. DASHBOARD
class ConnectionManager:
    def __init__(self):
        self.active_connections: list[WebSocket] = []
    async def connect(self, websocket: WebSocket):
        await websocket.accept()
        self.active_connections.append(websocket)
    def disconnect(self, websocket: WebSocket):
        self.active_connections.remove(websocket)
    async def broadcast(self, message: str):
        for connection in self.active_connections:
            try: await connection.send_text(message)
            except: pass

dashboard_manager = ConnectionManager()

# 4. STATE
class AuraState:
    def __init__(self):
        self.is_speaking = False 
        self.is_playing_music = False
        self.chat_history = [] 

state = AuraState()

# ==========================================
# HELPER FUNCTIONS
# ==========================================
def convert_audio_to_raw(source):
    try:
        if isinstance(source, str): 
            audio = AudioSegment.from_file(source)
        else:
            audio = AudioSegment.from_mp3(source)
        
        audio = audio.set_frame_rate(SAMPLE_RATE).set_channels(OUTPUT_CHANNELS).set_sample_width(2)
        return audio.raw_data
    except Exception as e:
        logger.error(f"Conversion Error: {e}")
        return None

async def generate_tts(text):
    if not text or len(text.strip()) == 0: return None
    mp3_filename = f"tts_{uuid.uuid4().hex}.mp3"
    try:
        communicate = edge_tts.Communicate(text, VOICE)
        await communicate.save(mp3_filename)
        raw_data = await asyncio.to_thread(convert_audio_to_raw, mp3_filename)
        if os.path.exists(mp3_filename): os.remove(mp3_filename)
        return raw_data
    except: return None

def run_local_stt(audio_bytes):
    try:
        audio = AudioSegment(data=audio_bytes, sample_width=2, frame_rate=SAMPLE_RATE, channels=INPUT_CHANNELS)
        audio = audio.set_channels(1) 
        temp_filename = f"temp_{uuid.uuid4().hex}.wav"
        audio.export(temp_filename, format="wav")
        segments, _ = stt_model.transcribe(temp_filename, beam_size=5, vad_filter=True)
        text = " ".join([segment.text for segment in segments])
        if os.path.exists(temp_filename): os.remove(temp_filename)
        return text.strip()
    except: return ""

def extract_command(text):
    text_lower = text.lower()
    for trigger in WAKE_WORDS:
        if trigger in text_lower:
            parts = text_lower.split(trigger, 1)
            if len(parts) > 1:
                command = parts[1].strip()
                return command if len(command) > 0 else "Hello"
    return None

async def stream_audio_safely(websocket: WebSocket, audio_data):
    if not audio_data: return True
    chunk_size = 1024
    sleep_time = 0.032 

    for i in range(0, len(audio_data), chunk_size):
        if websocket.client_state != WebSocketState.CONNECTED: return False
        
        if not state.is_speaking and not state.is_playing_music:
            return False

        try:
            await websocket.send_bytes(audio_data[i : i + chunk_size])
            await asyncio.sleep(sleep_time) 
        except: return False
    return True

# ==========================================
# 🎵 MUSIC ENGINE
# ==========================================
def get_random_song(category=None):
    folder_map = {
        "rap": "Baadshah, rap",
        "item": "item_songs",
        "relax": "relax mixed_genre",
        "travel": "travel"
    }
    target_folder = folder_map.get(category)
    
    if target_folder:
        path = os.path.join(MUSIC_BASE_DIR, target_folder, "**", "*.*") # Recursive search
        all_songs = glob.glob(path, recursive=True)
    else:
        path = os.path.join(MUSIC_BASE_DIR, "**", "*.*")
        all_songs = glob.glob(path, recursive=True)

    valid = ['.mp3', '.wav', '.m4a', '.flac']
    all_songs = [s for s in all_songs if os.path.splitext(s)[1].lower() in valid]

    if not all_songs: 
        logger.error(f"❌ No songs found in {MUSIC_BASE_DIR}")
        return None
    return random.choice(all_songs)

async def play_music_task(websocket: WebSocket, category=None):
    song_path = get_random_song(category)
    if not song_path:
        return

    logger.info(f"🎵 Playing: {os.path.basename(song_path)}")
    state.is_playing_music = True

    try:
        raw_audio = await asyncio.to_thread(convert_audio_to_raw, song_path)
        await stream_audio_safely(websocket, raw_audio)
    except Exception as e:
        logger.error(f"Music Error: {e}")
    finally:
        state.is_playing_music = False
        logger.info("🎵 Music Finished")

# ==========================================
# 🧠 INTELLIGENCE & LOGIC
# ==========================================
def check_for_keywords(text):
    """Safety Net: Direct mapping if LLM fails"""
    t = text.lower()
    if "stop" in t: return "STOP_MUSIC"
    if "rap" in t and "play" in t: return "rap"
    if "item" in t and "play" in t: return "item"
    if "relax" in t and "play" in t: return "relax"
    if "travel" in t and "play" in t: return "travel"
    if "song" in t and "play" in t: return "random"
    if "music" in t and "play" in t: return "random"
    if "spotify" in t and "play" in t: return "random"
    return None

async def handle_tags(text):
    tag_pattern = re.compile(r'\{\{(.*?)\}\}')
    matches = tag_pattern.findall(text)
    clean_text = text
    music_req = None

    for tag in matches:
        tag = tag.strip()
        logger.info(f"⚡ Action: {tag}")
        
        if "LIGHT" in tag or "FAN" in tag:
            await dashboard_manager.broadcast(tag)
        
        elif tag == "STOP_MUSIC":
            state.is_playing_music = False
        elif tag in ["PLAY_RAP", "PLAY_ITEM", "PLAY_RELAX", "PLAY_TRAVEL", "PLAY_RANDOM"]:
            music_req = tag.replace("PLAY_", "").lower()

        clean_text = clean_text.replace(f"{{{{{tag}}}}}", "")

    return clean_text.strip(), music_req

async def speak_response_task(websocket: WebSocket, command_text):
    if state.is_playing_music:
        state.is_playing_music = False
        await asyncio.sleep(0.5)

    state.is_speaking = True
    
    # 🔴 KEYWORD SAFETY NET
    # If the user asks for songs, we PRE-SET the music requirement
    # This guarantees music plays even if LLM ignores the tag.
    forced_music = check_for_keywords(command_text)
    if forced_music == "STOP_MUSIC":
        state.is_playing_music = False
        return # Don't even ask LLM

    state.chat_history.append({'role': 'user', 'content': command_text})
    if len(state.chat_history) > 10: state.chat_history = state.chat_history[-10:]

    try:
        try: await websocket.send_text("thinking")
        except: pass

        messages_payload = [{'role': 'system', 'content': SYSTEM_PROMPT}] + state.chat_history

        try: await websocket.send_text("speaking")
        except: pass

        stream = ollama.chat(
            model='llama3.2:latest',
            messages=messages_payload,
            stream=True,
        )

        buffer = ""
        full_response = ""
        split_pattern = re.compile(r'(?<=[.?!])\s')
        next_music = forced_music # Default to forced choice

        for chunk in stream:
            if websocket.client_state != WebSocketState.CONNECTED: break
            content = chunk['message']['content']
            
            # Debug what LLM is saying
            # logger.info(f"🤖 AI Said: {content}") 

            buffer += content
            full_response += content
            
            if "{{" in buffer and "}}" in buffer:
                buffer, m = await handle_tags(buffer)
                if m: next_music = m # LLM tag overrides/confirms

            parts = split_pattern.split(buffer)
            if len(parts) > 1:
                to_speak = parts[0].strip()
                buffer = " ".join(parts[1:])
                to_speak, m = await handle_tags(to_speak)
                if m: next_music = m

                if len(to_speak) > 1:
                    audio = await generate_tts(to_speak)
                    await stream_audio_safely(websocket, audio)

        buffer, m = await handle_tags(buffer)
        if m: next_music = m
        if len(buffer.strip()) > 0:
            audio = await generate_tts(buffer.strip())
            await stream_audio_safely(websocket, audio)

        clean_memory, _ = await handle_tags(full_response)
        state.chat_history.append({'role': 'assistant', 'content': clean_memory})

        # 🔴 PLAY MUSIC
        if next_music:
            logger.info(f"▶️ Starting Music Queue: {next_music}")
            asyncio.create_task(play_music_task(websocket, next_music))

    except Exception as e:
        logger.error(f"Speak Error: {e}")
    finally:
        state.is_speaking = False
        try: await websocket.send_text("listening") 
        except: pass

# ==========================================
# MAIN LOOP
# ==========================================
@app.websocket("/ws/audio")
async def audio_websocket(websocket: WebSocket):
    await websocket.accept()
    logger.info("🔌 Connected")
    try: await websocket.send_text("listening")
    except: return

    silence_counter = 0
    is_recording = False
    buffer = bytearray()
    
    try:
        while True:
            try:
                data = await asyncio.wait_for(websocket.receive_bytes(), timeout=5.0)
            except asyncio.TimeoutError:
                try: await websocket.send_text("ping")
                except: break
                continue
            
            if len(data) == 0: continue

            if state.is_speaking or state.is_playing_music: 
                continue 

            chunk = AudioSegment(data, sample_width=2, frame_rate=SAMPLE_RATE, channels=INPUT_CHANNELS)
            
            if chunk.rms > SILENCE_THRESHOLD:
                is_recording = True
                silence_counter = 0
                buffer.extend(data)
            else:
                if is_recording:
                    silence_counter += 1
                    buffer.extend(data) 
            
            if is_recording and silence_counter > SILENCE_DURATION_FRAMES:
                if len(buffer) > 16000: 
                    audio_copy = bytes(buffer)
                    buffer.clear()
                    is_recording = False
                    silence_counter = 0
                    
                    user_text = await asyncio.to_thread(run_local_stt, audio_copy)
                    if user_text and len(user_text) > 1:
                        command = extract_command(user_text)
                        if command:
                            logger.info(f"✅ Command: '{command}'")
                            
                            if "stop" in command.lower():
                                state.is_playing_music = False
                                logger.info("🛑 Stopping Music")
                                await websocket.send_text("thinking")
                                await asyncio.sleep(0.5)
                                await websocket.send_text("listening")
                                continue 

                            asyncio.create_task(speak_response_task(websocket, command))
                        else:
                            logger.info(f"💤 Ignored: '{user_text}'")
                    buffer.clear()
                else:
                    buffer.clear()
                    is_recording = False
                    silence_counter = 0

    except WebSocketDisconnect:
        logger.warning("🔌 Disconnected")
        state.chat_history = [] 
    except Exception as e:
        logger.error(f"❌ Error: {e}")

@app.get("/")
async def get():
    with open("dashboard.html", "r", encoding="utf-8") as f:
        return HTMLResponse(content=f.read())

@app.websocket("/ws/dashboard")
async def websocket_dashboard(websocket: WebSocket):
    await dashboard_manager.connect(websocket)
    try:
        while True: await websocket.receive_text()
    except WebSocketDisconnect:
        dashboard_manager.disconnect(websocket)

if __name__ == "__main__":
    import uvicorn
    print("🚀 AURA SERVER (Final Music Fix)")
    uvicorn.run(app, host="0.0.0.0", port=8000)