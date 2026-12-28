# Positron ChatBox

A pure-resource PXI v3 standalone chat app: HTML, CSS, strict ES5 JavaScript, a tiny custom speech-bubble icon and one fixed SQLite migration. No native binaries. Requires a matching Positron runtime with SQL, HTTP streaming, clipboard and softkey services. It runs independently alongside the browser, without an address bar; the native window title shows live chat status.

## Run and package

From the repository root (create `tmp` first):

```powershell
positron.exe --app-dir "positron_app/examples/chatbox"
python scripts/package_app.py positron_app/examples/chatbox tmp/chatbox.pxi
positron.exe --install "tmp/chatbox.pxi"
positron.exe --app org.positron.chatbox
```

Approve the native permissions dialog. Development directories have separate data identities and prompt on each launch; installed `--app` launches retain data without another approval. Packaging refuses an existing output. Keep resources still while packaging; exit normally before modifying them. Resource-only updates must retain this schema and permission set.

## Use

Native softkeys provide New Chat/Chats on the left and a Menu with view switching, Regenerate and Clear Chat on the right. Host D-Pad and Exit commands remain available. All in-page buttons still work with mouse or touch.

Settings: enter a base URL, optional key and model, then Save Provider. OpenAI-compatible (`/chat/completions` — OpenAI, DeepSeek, OpenRouter, Ollama), OpenAI Responses (`/responses`), Anthropic Messages and Gemini GenerateContent are supported. OpenAI adapters omit Authorization for an empty key. Use HTTPS except for trusted loopback/local development. Save sets the default provider and applies system prompt, context turns and SSE toggle to the active chat; new chats inherit these defaults. Provider deletion requires two clicks and refuses providers still used by conversations.

Chats supports title/message LIKE search (`%` and `_` are wildcards), eight-row pagination, pinning, rename and two-click atomic deletion. Chat shows up to twelve messages per page with timestamps, Clear requires two clicks, Regenerate replaces the latest assistant reply using the latest user context, Stop saves the partial reply, and clicking any message card copies its raw Markdown while flashing a toast in the native title bar (which also shows `[Thinking]`/`[Replying]` live). HTTP failures retain the prompt and prior messages; sending it again retries the existing failed turn without duplicating its user message.

## Boundaries

Keys are plaintext in the app's local SQLite database, not a secure credential vault. TLS is limited to TLS 1.2 and the runtime's certificate/clock support. No tools, attachments, images, full Markdown, proxy-specific streaming or automatic retries. Context is bounded to 24 turns and a JSON body below 160 KiB; stored replies support up to 50 KiB UTF-8 (heavily escaped text may hit the SQL envelope limit earlier). The native composer has a separate 8 KiB text-read budget; shorten oversized prompts. Large messages remain intact in storage/copy but display a 600-character preview, and older context is dropped to fit the request. Replies over the limit are stopped with a warning. Formatting escapes HTML and limits Markdown expansion; code is never executed. Smooth scrolling falls back to immediate scrolling on CE. Normal restart persistence is not a power-loss guarantee. WM6/CE touch, SIP, rotation, fonts and real remote services still need human verification.

Run `python scripts/test_chatbox_pxi_win32.py --configuration Debug` (or `Release`) for isolated real-EXE loopback verification. It smoke-tests the pristine resources, then appends a driver only to isolated copies under `tmp` to exercise the original UI listeners and packaged cold restart. Author resources are never instrumented. Clipboard access denied by a noninteractive desktop is reported explicitly; rerun in a desktop session to verify it.
