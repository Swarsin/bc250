# BC-250 Qwen4 in Orca for Apple Silicon

Use a terminal tab in your **Mac project worktree**. The model runs on the board. The local Pi client can read the current project. Your other providers and agent settings stay separate. Pi's tool list limits the available actions but does not sandbox file access. Use a clean worktree and review diffs before accepting edits.

## First use

Copy this folder once from the BC-250. Run the following in an Orca terminal on the Mac. If the destination already exists, choose a fresh folder name and adjust the paths below.

```bash
scp -r <user>@<bc250-ip>:board_work/llm/orca-mac ~/bc250-orca
ssh-keyscan -t ed25519 <bc250-ip> | sed 's/^[^ ]*/bc250-local/' > ~/bc250-orca/known_hosts
```

Check the board's Ed25519 fingerprint on first connection (compare against `ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub` on the board). Enter the board user's password only in SSH, if prompted. Do not accept a mismatched key.

```bash
bash ~/bc250-orca/launch
```

The first launch downloads and checks the official [Pi v1.10.0](https://github.com/earendil-works/pi/releases/tag/v1.10.0) binary for macOS arm64. Only this folder is used for the runtime and Pi user settings. No Node or API subscription is needed. No persistent Pi session file is requested. The SSH tunnel uses the board's public host key saved in known_hosts. The script stops its tunnel on exit. Run one instance at a time. Running Pi from this tab keeps your other Orca agents unchanged.

For a first check, ask Pi to read a file you know and verify a specific value. Look for an actual read operation in the terminal. Huihui sometimes supplied placeholders in a minimal API test. The launcher explicitly asks it to wait for tool results. Linux Pi passed a read and a small edit with that instruction. The Mac connection still needs a first run.

## Modes

| Command | Use |
|---|---|
| `bash ~/bc250-orca/launch` | Code review with read, grep, find and ls tools |
| `bash ~/bc250-orca/launch edit` | Also allow direct edits and writes to files. Review the resulting diff. No shell tool. |
| `bash ~/bc250-orca/launch chat` | General questions without tools |
| `bash ~/bc250-orca/launch tunnel` | Connect an existing OpenAI-compatible client instead of Pi. Keep the terminal open. |

In tunnel mode, set the client base URL to `http://127.0.0.1:18081/v1`, model `qwen4-35b-a3b`, chat completions, context 65536. Use `local-only` if a client insists on an API key. Never use a subscription token. Authentication is provided by SSH. The local model API does not check that placeholder. Limit output to 3072 tokens and use `chat_template_kwargs.enable_thinking=false` for quick replies if the client supports it.

## If connection fails

Check `~/board_work/llm/qwen status` on the board. The model server must be running and the Mac must be able to SSH to the BC-250. Pass your board address with `BC250_HOST=<user>@<bc250-ip> bash ~/bc250-orca/launch`. A blocked SSH port requires checking the network and host firewall. No firewall rules were changed. The launcher uses standard SSH identities or password authentication. Closing the terminal or losing Wi-Fi can require relaunching. If the local forward is in use, close the previous tunnel before starting a new one.

[Orca supported agents](https://orca.dev/docs/agents/supported) · [Pi model configuration](https://docs.pi.dev/latest/models-configuration) · [Pi CLI](https://docs.pi.dev/latest/cli)
