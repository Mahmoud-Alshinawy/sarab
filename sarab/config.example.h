// Copy to config.h (gitignored) and fill in real values.
// These are the vendor's settings. The owner's Wi-Fi and Telegram chat
// are entered on the "Sarab-Setup" page and saved on the device.
#pragma once

#define TG_TOKEN        "123456:ABC-your-bot-token"
#define TG_BOT_USERNAME "YourSarabBot"     // without the @

// Any OpenAI-compatible /chat/completions endpoint.
#define LLM_URL         "https://api.openai.com/v1/chat/completions"
#define LLM_KEY         "sk-your-key"
#define LLM_MODEL       "gpt-4o-mini"

#define CAM_HOSTNAME    "IPCAM-3F2A"
