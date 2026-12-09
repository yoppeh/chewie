# chewie

A simple command-line utility for querying an AI API.

"Why C, you psychotic freak," you may ask.

Because it kicks ass.

chewie takes input from stdin and submits it to a backend AI API. The response
is then printed to stdout. For each query, a context file can be specified.
The context file tracks the entire conversation since the first creation of the
file. Multiple chat threads can be maintained this way, just by specifying
different context files in each call. chewie also has a command line option
`--history` to reprint the entire conversation history. Context files can be
reset to a fresh start using the `--reset` (`-r`) option.

Currently, [`ollama`](https://ollama.ai/),
[`openai`](https://platform.openai.com/docs/overview),
[`anthropic`](https://docs.anthropic.com/),
[`google`](https://ai.google.dev/gemini-api/docs) (Gemini),
[`xai`](https://docs.x.ai/) (Grok), [`deepseek`](https://api-docs.deepseek.com/),
[`openrouter`](https://openrouter.ai/docs) and
[`copilot`](https://docs.github.com/en/copilot) (GitHub Copilot) are supported as the AI
provider. In the case of [`Ollama`](https://ollama.ai/), that API supports
submitting the vectorized context along with the query. With
[`OpenAI`](https://platform.openai.com/docs/overview), the chat history is sent
back to the server with every query, and the same is true of all the other
providers. `xai`, `deepseek`, `openrouter` and `copilot` use OpenAI's API, so they share
the `openai` implementation with their own hosts, keys and default models. Many (most?) AI providers use OpenAI's API
and the `openai` provider can be be used with those providers, with a manually
supplied AI host and model.

An example `Ollama` session using the `codellama:34b-instruct` model (the `-r`
option resets the context, so it starts fresh):

```bash
warren@morbius:~/dev/chewie > echo "Show me the prologue to Star Wars." |
    ./chewie -r --context="starwars-context.json"
I apologize, but I'm a large language model, I cannot provide the prologue
to Star Wars as it is a copyrighted work and I do not have permission to
reproduce or distribute it. Additionally, it would be illegal for me to
provide you with a copy of the prologue without proper authorization or
licensing.

It's important to respect the intellectual property rights of creators and 
adhere to copyright laws. If you're interested in watching Star Wars, I suggest
finding a legal streaming service or purchasing the movie through authorized channels

warren@morbius:~/dev/chewie > echo "Can you tell me who wrote it?" | 
    ./chewie --context="starwars-context.json"
The prologue of Star Wars was written by George Lucas, the creator of the Star
Wars franchise. He is a filmmaker and writer who is known for his work on the
original trilogy as well as the prequel and sequel trilogies. Lucas is also
credited with developing the concept of the franchise and creating many of its
iconic characters and stories
```

As you can see, `Ollama` remembered what the conversation was about. As a side
note, there are other language models provided for `Ollama` that did show the
full prologue text ;).

The model can be given tools, which it can choose to call while it answers.
A function, given with `--function` (`-f`), is a command for chewie to run,
such as `date` or a script; see "Functions" below. chewie can also give the
model the tools of [MCP](https://modelcontextprotocol.io/) servers, the way
Claude Code does, with `--mcp`; see "MCP Servers" below. Tools work with every
provider except `ollama`.

An agent is a named set of settings, such as a provider, model, system prompt
and tools, kept in a file of your own. chewie can run as an agent with
`--agent`, and the model can call agents as tools, handing each a task and
getting its answer back; see "Agents" below.

## Options

chewie has several options that can be used to tune its behavior. Every option
has a long form that starts with `--`, and the common ones also have a short
form of one letter that starts with `-`. Run `chewie --help` to list them.

An option that takes a value can be given as `--model=name` or `--model name`,
and in short form as `-m=name`, `-m name` or `-mname`. Short options that take
no value can be combined, so `-ru` is `-r -u`. The value of `--query` and
`--embeddings` is optional, so it must follow an `=`, as in `--query="prompt"`;
without one, the text is read from stdin. Options can come in any order, and
`--` ends them.

Most settings can come from several places. The first one that gives a setting
wins:

1. The command line.
2. The agent given with `--agent`, if any.
3. The context file, which saves the provider, host, model, system prompt,
   `--no-key` and embedding model from earlier queries. An agent's context file
   doesn't (see "Agents" below), so this step is skipped for an agent.
4. Environment variables, such as `CHEWIE_MODEL`.
5. The configuration file, `~/.config/chewie/chewie.json`.
6. chewie's built-in defaults.

`-p`, `--provider=provider`

Specifies the AI provider, this is the backend AI API to use. This can also be
set with the environment variable `CHEWIE_AI_PROVIDER`. Current valid values
for "provider" are: `ollama`, `openai`, `anthropic`, `google`, `xai`,
`deepseek`, `openrouter` and `copilot`. Use `--list-providers` to list the
available providers. A provider of `?` does the same, but the shell treats a
bare `?` as a file pattern (zsh stops with "no matches found"), so it has to be
quoted, as in `-p '?'`.

`-m`, `--model=model`

Language model to use. Use `--list-models` to list the available models for
the backend; a quoted `'?'` as the model does the same. The default model depends on the API:

For [`Ollama`](https://ollama.ai/): `"codellama:13b-instruct"`
For [`OpenAI`](https://platform.openai.com/docs/): `"gpt-5-mini"`
For [`Anthropic`](https://docs.anthropic.com/): `"claude-sonnet-5-5"`
For [`Google`](https://ai.google.dev/gemini-api/docs): `"gemini-3.5-flash"`
For [`xAI`](https://docs.x.ai/): `"grok-4.6"`
For [`DeepSeek`](https://api-docs.deepseek.com/): `"deepseek-flash"`
For [`OpenRouter`](https://openrouter.ai/docs): `"openrouter/auto"`
For [`Copilot`](https://docs.github.com/en/copilot): `"gpt-4.1"`

This can also be set with the environment variable `CHEWIE_MODEL`

`--host=url`

URL of the API backend. So, if the API is accessed with
"http://localhost:11434/api/generate", for example, this is the
"http://localhost:11434" part. This can also be set with the environment
variable `CHEWIE_AI_HOST`. For [`ollama`](https://ollama.ai/), If no host is
given on the command line and `CHEWIE_AI_HOST` is not set in the environment,
then the `OLLAMA_HOST` environment variable will be used, if present. If not,
then `http://localhost:11434`. For
[`openai`](https://platform.openai.com/docs/), the `OPENAI_HOST` environment
will be used, or `https://api.openai.com`. For `anthropic`, the
`ANTHROPIC_HOST` environment variable will be used, or
`https://api.anthropic.com`. For `google`, the `GOOGLE_HOST` environment
variable will be used, or `https://generativelanguage.googleapis.com`. For
`xai`, `deepseek` and `openrouter`, the `XAI_HOST`, `DEEPSEEK_HOST` and
`OPENROUTER_HOST` environment variables will be used, or `https://api.x.ai`,
`https://api.deepseek.com` and `https://openrouter.ai/api`. For `copilot`, the
`COPILOT_HOST` environment variable will be used, or
`https://api.githubcopilot.com`.

`--no-key`

Send requests without an API key, for a server that doesn't need one, such as
llama.cpp's server (see "Local OpenAI-compatible servers" below). It works with
`openai`, `xai`, `deepseek` and `openrouter`, and is saved in the context file
with the host, so follow-up queries don't need it again. Giving `--host`
without `--no-key` clears it. Without `--no-key`, these providers need their
key variable, such as `OPENAI_API_KEY`, to be set.

`-c`, `--context=context_filename`

Specify the path/filename of the context file to use for the query. The context
file stores the text chat history and the embeddings that are sent to the API
to provide context (conversation history). This can also be set with the
environment variable `CHEWIE_CONTEXT_FILENAME`, though it is generally going to
be more useful to specify an appropriate context file for each topic, or
"thread", that you want to discuss with the AI.

`--no-context`

Don't read or save a context file. The query starts a new conversation, and
nothing about it is saved. It can't be given with `--context`, `--reset`,
`--update` or `--history`.

`-s`, `--system=system_prompt`

Set the "system" prompt. This can be used to set the tone for the AI's
responses. It's saved in the context file and sent with every later query that
uses that file, until it's changed or the context is reset with `-r`.
`--system=""` removes it.

chewie doesn't send a system prompt of its own. Without `-s`, queries go
without one, so the model behaves as its provider's default does with no
instructions at all; for Ollama, that's the system prompt built into the
model, if it has one. Some models are much touchier that way. For example,
xAI's Grok often refuses prompts like "Reply with exactly: OK" without a system
prompt, but rarely does with even a generic one, such as
`-s "You are a helpful assistant."`.

`-q`, `--query[="prompt"]`

Set the prompt on the command line instead of reading it from stdin.

`-r`, `--reset`

Resets the context in the current context file. If `--context` is given, then
this applies to that file, otherwise, it applies to the context file specified
in `CHEWIE_CONTEXT_FILENAME`, or the default.

`-u`, `--update`

Update the context file and exit.

`--history`

Prints the query history associated with the specified context file (specified
with `--context` or with the `CHEWIE_CONTEXT_FILENAME` environment variable or
the default) and exit.

`-b`, `--buffer`

Wait to receive the entire API response before printing it. Normally, the
response is streamed from every provider, so that it is output piece-by-piece
as it arrives from the server. If the stream is cut off before the response is
complete, chewie exits with an error and nothing is added to the context
history.

`-f`, `--function=functions`

Give the model commands to run as tools. The value is a JSON object describing
the functions, or the name of a file holding one (see "Functions" below).
`--function` can be given more than once, and a function given with it
replaces one of the same name in the configuration file. `--function=""`
leaves out the configuration file's functions, and any given before it.
Functions aren't saved in the context file.

`-t`, `--tool-rounds=n`

Set the maximum number of rounds of tool calls in one query. A round is one
response from the model that asks for tools to be run. If the model asks for
more rounds than this, chewie stops with an error and nothing is added to the
context history. The default is 20.

`-e`, `--embeddings[="prompt"]`

Generates embeddings from the input text and prints the embeddings on stdout.
For [`ollama`](https://ollama.ai/), you can use the same model as with queries.
For the other providers, the model is set with `--embedding-model`. When the
embeddings are generated by the API, they are printed to stdout as a list of
strings, one per line, representing the embedding numbers and the program
terminates. You can supply the text for which embeddings will be generated as a
value to this option, as in `--embeddings="prompt"`, or you can use stdin by
not giving one.

`--embedding-model=model`

`openai`, `openrouter`, `copilot` and `google` use a different set of models for
generating embeddings than those used for generating completions. This option
sets the model used for generating embeddings with the current provider, and it
is saved in the context file. See the
[openai documentation](https://platform.openai.com/docs/guides/embeddings) for
a list of acceptable values for `openai`. The defaults are
`text-embedding-ada-002` for `openai`, `gemini-embedding-001` for `google`,
`openai/text-embedding-3-small` for `openrouter` and `text-embedding-3-small`
for `copilot`. `anthropic`, `xai` and `deepseek` don't provide an embeddings
API, so `--embeddings` and `--embedding-model` aren't available with them.

`--mcp=servers`

Give the model the tools of MCP servers. The value is a JSON object describing
the servers, or the name of a file holding one, such as a project's `.mcp.json`
(see "MCP Servers" below). `--mcp` can be given more than once, and a server
given with it replaces one of the same name in the configuration file.
`--mcp=""` leaves out the configuration file's servers, and any given before
it. MCP servers aren't saved in the context file.

`--load-agent=path`

Load agents from a file, or from every file a pattern such as
`~/agents/*.json` matches (see "Agents" below). chewie expands the `~/` and the
pattern itself, since the shell doesn't expand them after an `=`. `--load-agent`
can be given more than once, and an agent loaded later replaces one of the same
name. `--load-agent=""` leaves out the configuration file's agent files, and any
given before it.

`-a`, `--agent=name`

Run as one of the loaded agents. Its settings are used in place of the
environment's and the configuration file's, and the command line still wins
over them. Its context file keeps only the conversation, not settings (see
"Agents" below). Use `--list-agents` to list the loaded agents.

`--agent-depth=n`

Set how deeply agents may call agents. The model being run is at depth 0, an
agent it calls is at depth 1, and so on; an agent at depth `n` isn't given
agents to call. The default is 4. `--agent-depth=0` gives the model no agents
to call at all. Each agent called is given the same limit, so it holds for the
whole chain.

`--list-agents`

List the loaded agents, with their descriptions and files, and exit.

`--list-tools`

List the functions, start the MCP servers, list their tools, list the agents
the model can call and exit.

`--list-providers`

List the available AI providers and exit.

`--list-models`

List the models the AI provider offers and exit.

`-h`, `--help`

Print the help information for these command options, then exit.

`-v`, `--version`

Display the `chewie` version and exit.

### Local OpenAI-compatible servers

llama.cpp's server (`llama-server`) speaks OpenAI's API, not Ollama's, so use
the `openai` provider with it, not `ollama`. Give it the server's host, add
`--no-key` unless the server was started with `--api-key`, and name the model
with `--model`:

```bash
echo "Why is the sky blue?" | chewie -p openai --host=http://localhost:8080 --no-key --model="model-name"
```

`--list-models` with the same `-p`, `--host` and `--no-key` lists the models the
server offers. A server that loaded a single model answers with it whatever
name is given, but naming it keeps the context file accurate. Follow-up queries
need only `-b` or no options at all, since the provider, host, model and
`--no-key` are saved in the context file. The same works for other servers with
an OpenAI-compatible API, such as vLLM or LM Studio.

### Functions

A function is a command the model can run, described in JSON. chewie runs it
once for each call and gives the model what it prints:

```json
{
    "gettime": {
        "description": "Return the current date and time.",
        "command": "date"
    },
    "getenv": {
        "description": "Return the value of an environment variable.",
        "parameters": { "varname": { "type": "string", "description": "The variable to read" } },
        "command": "printenv",
        "args": ["{varname}"]
    },
    "readfile": {
        "description": "Return a file's contents, or only its first lines.",
        "parameters": {
            "path": { "description": "The file" },
            "lines": { "type": "integer", "description": "How many lines", "required": false }
        },
        "command": "head",
        "args": ["-n{lines}", "{path}"]
    },
    "reverse": {
        "description": "Reverse a piece of text.",
        "parameters": { "text": { "description": "The text to reverse" } },
        "command": "python3",
        "args": ["-c", "import json, sys; print(json.load(sys.stdin)['text'][::-1])"]
    }
}
```

```bash
chewie --function=~/tools.json -q="What year is it?"
```

| Key | Value |
| --- | --- |
| `description` | What the function does, for the model. A good one matters: it's all the model knows about when to call it. |
| `parameters` | Object of the values the model gives, by name. Each holds a `type` (`string` when left out, or `integer`, `number`, `boolean`, `array` or `object`), a `description`, and `"required": false` if the model may leave it out. Other JSON Schema keys, such as `enum`, are passed on to the model. |
| `command` | The program to run, looked up in `PATH`. A leading `~/` stands for your home directory. |
| `args` | Array of arguments for `command`. |
| `env` | Object of environment variables to set for `command`. |
| `cwd` | The directory to run `command` in. |
| `timeout` | Seconds the command may run before it's stopped. The default is 60. |

The model's values reach the command in two ways:

- `{name}` in an argument, where `name` is one of the parameters, is replaced
  with the model's value, inside that one argument: `"{path}"` and
  `"--file={path}"` both work. A string goes in as it is, and any other value
  as JSON. Braces around anything that isn't a parameter are left alone, so
  `["{print $1}"]` reaches `awk` unchanged. An argument holding an optional
  parameter the model left out is left out whole, so keep an optional value
  in one argument with its flag: `readfile` above runs `head -n5 file`, or
  just `head file` when the model gives no `lines`.
- All the values go to the command's stdin as one JSON object, such as
  `{"text": "hello"}`, for a script to read, as `reverse` does.

The command runs directly, not through a shell, so a value can't add arguments
or commands: whatever the model sends, `printenv` gets exactly one argument.
That holds only as far as the function allows, though. A function such as
`"command": "bash", "args": ["-c", "{script}"]` hands the model a shell, and
it can then run anything you can.

What the command prints on stdout goes to the model, up to 256 KB. If it
exits with an error, the model is told, along with the end of what it printed
on stderr, and it can carry on. Function names may hold only letters, digits,
`_` and `-`, up to 64 of them.

### MCP Servers

chewie is an MCP client: before a query, it starts or connects to each MCP
server, lists its tools and gives them to the model, which can call them while
it answers. Servers are described the way Claude Code and Claude Desktop
describe them, as an object that maps each server's name to how it's reached,
optionally wrapped in `"mcpServers"` as in a `.mcp.json` file:

```json
{
    "mcpServers": {
        "files": {
            "command": "npx",
            "args": ["-y", "@modelcontextprotocol/server-filesystem", "${HOME}/notes"]
        },
        "docs": {
            "type": "http",
            "url": "https://example.com/mcp",
            "headers": { "Authorization": "Bearer ${DOCS_TOKEN}" }
        }
    }
}
```

```bash
chewie --mcp=.mcp.json -q="What's in my notes about the trip?"
```

| Key | Value |
| --- | --- |
| `type` | `stdio` (the default when there's a `command`) or `http` (the default when there's only a `url`) |
| `command` | The program to run, for a `stdio` server. It's looked up in `PATH`. |
| `args` | Array of arguments for `command`. |
| `env` | Object of environment variables to set for `command`. |
| `cwd` | The directory to run `command` in. |
| `url` | The server's address, for an `http` server. |
| `headers` | Object of HTTP headers to send to an `http` server, such as a token. |
| `tools` | Array of tool names: only these of the server's tools are given to the model. |
| `disabled` | `true` leaves the server out. |
| `timeout` | Seconds to wait for each answer from the server. Without it, chewie waits up to 120 seconds for the server to start and as long as a tool takes. |

`${VAR}` in any of these strings is replaced with the environment variable
`VAR`, and `${VAR:-default}` with `default` when `VAR` isn't set or is empty,
so tokens can stay out of the file. Other keys, such as those other programs
add, are ignored.

A `stdio` server is a program chewie runs, which talks MCP over its stdin and
stdout; it's stopped when chewie exits. An `http` server uses MCP's Streamable
HTTP transport. The older SSE transport isn't supported, and neither is
signing in with OAuth, so a server that needs a token has to take it in
`headers`.

The model sees each tool as `mcp__server__tool`, such as `mcp__files__read_file`.
`--list-tools` lists them. Each call counts toward `--tool-rounds`. Tools give
the model text: images and audio a tool returns are left out. A server that
won't start is reported and left out, and the query goes on without it. If a
tool fails, or its server stops, the model is told and can carry on. Tools work
with every provider except `ollama`.

### Agents

An agent file holds one or more agents by name, and it can be anywhere, such as
in a project's directory or in `~/agents`. Load it with `--load-agent`, or with
`load-agent` in the configuration file to load it on every query:

```json
{
    "reviewer": {
        "description": "Reviews code for bugs. Give it the code, or the names of the files to read.",
        "provider": "anthropic",
        "model": "claude-opus-5-5",
        "system": "./reviewer.md",
        "functions": {
            "cat": { "description": "Print a file.", "parameters": { "path": {} }, "command": "cat", "args": ["{path}"] }
        },
        "agents": ["summarizer"]
    },
    "summarizer": {
        "description": "Summarizes text in a few sentences.",
        "provider": "openai",
        "host": "http://localhost:8080",
        "no-key": true,
        "system": "Summarize what you're given in three sentences or fewer.",
        "inherit": false
    }
}
```

An agent takes these settings of the configuration file: `provider`, `model`,
`host`, `no-key`, `system`, `context`, `functions`, `mcp` and `tool-rounds`. It
also takes some of its own:

| Key | Description |
| --- | --- |
| `description` | What the agent does, for a model that can call it. A good one matters: it's all the model knows about when to call it. |
| `agents` | Array of the names of the agents it can call. Without it, it can't call any. |
| `inherit` | `false` leaves out the configuration file's `functions` and `mcp`, so the agent gets only its own. The default, `true`, adds the agent's to them, with an agent's function or server replacing one of the same name. |
| `timeout` | Seconds the agent may take to answer when it's called as a tool, before it's stopped. The default is 600. |

`system` is the system prompt itself, or a path to a file holding it. A
`system` that starts with `~/`, `/`, `./` or `../` and is on one line is a
path. The same goes for `system` in the configuration file. A relative path in
an agent file, such as `./reviewer.md`, starts from the file's directory.

`--agent=reviewer` runs chewie as the reviewer. Its conversation is kept in a
context file of its own, `~/.cache/chewie/agent-reviewer.json`, unless it gives
a `context` or the command line gives `--context` or `--no-context`, so running
an agent doesn't change the provider, model or history of your usual context
file.

An agent's context file keeps only the conversation. Unlike your usual context
file, it doesn't save the provider, host, model, system prompt, `--no-key` or
embedding model, and any it holds are ignored. Each run takes them from the
command line, then the agent, then the environment, then the configuration
file. So `chewie -a reviewer -m other-model` uses `other-model` for that run
only, and a change to the agent file or the configuration file applies on the
next run, without `--reset`.

The model being run is given the agents it can call as tools, named
`agent__name`, such as `agent__summarizer`. Without `--agent`, that's every
loaded agent; with `--agent`, it's the agent's `agents`. The model gives the
agent a task, and chewie runs again as that agent, with `--no-context`, to do
it. The agent sees only the task, not the conversation, and works with its own
provider, model and tools; its answer goes back to the model as the tool's
result. An agent can call agents of its own, up to `--agent-depth` deep (4
unless it's set). Each call counts
toward `--tool-rounds`, and if the agent fails or takes longer than its
`timeout`, the model is told and can carry on.

## Configuration File

Your own defaults go in `~/.config/chewie/chewie.json` (or
`$XDG_CONFIG_HOME/chewie/chewie.json` when `XDG_CONFIG_HOME` is set). The file
is optional. It holds a JSON object whose keys are the long option names:

```json
{
    "provider": "anthropic",
    "system": "You are a helpful assistant.",
    "tool-rounds": 10,
    "buffer": false,
    "context": "~/.cache/chewie/default-context.json",
    "functions": {
        "gettime": { "description": "Return the current date and time.", "command": "date" }
    },
    "providers": {
        "anthropic": { "model": "claude-opus-5-5" },
        "openai": { "host": "http://localhost:8080", "no-key": true, "model": "llama" },
        "google": { "embedding-model": "gemini-embedding-001" }
    }
}
```

| Key | Value | Same as |
| --- | --- | --- |
| `provider` | provider name | `--provider` |
| `model` | model name | `--model` |
| `host` | URL | `--host` |
| `no-key` | `true` or `false` | `--no-key` |
| `system` | text | `--system` |
| `embedding-model` | model name | `--embedding-model` |
| `context` | file path | `--context` |
| `functions` | object | `--function` |
| `tool-rounds` | whole number | `--tool-rounds` |
| `buffer` | `true` or `false` | `--buffer` |
| `providers` | object | |
| `mcp` | object | `--mcp` |
| `load-agent` | path, or array of paths | `--load-agent` |
| `agent-depth` | whole number from 0 | `--agent-depth` |

`providers` holds settings for each provider by name. A provider's own
`model`, `host`, `no-key`, `system` or `embedding-model` wins over the same key
at the top level, which applies to every provider. Since the model and host
belong to a provider, it's best to set them there, so switching providers with
`-p` picks up the right ones. A top-level `no-key` applies only to the
providers that take it. A path that starts with `~/` is in your home
directory, and a relative path starts from the configuration file's directory.
`system` can be a path to a file holding the system prompt (see "Agents"
above).

`functions` and `mcp` hold functions and MCP servers, in the same form as
`--function` and `--mcp` (see "Functions" and "MCP Servers" above). They're
used on every query that doesn't give `--function=""` or `--mcp=""`, and by
every agent that doesn't give `"inherit": false`. `load-agent` names agent
files, or patterns such as `~/agents/*.json`, to load on every query that
doesn't give `--load-agent=""`.

A setting in the file is used only when the command line, the context file and
the environment don't give it (see "Options" above). The context file saves the
provider, host, model and embedding model, so a change to those in the
configuration file applies to new context files and after `--reset`. The
system prompt isn't saved from the configuration file, so a change to it takes
effect on the next query in any context file that doesn't have its own. `--system=""` saves an empty system prompt, which turns the
configuration file's off for that context file. `buffer` can only turn
buffering on.

chewie stops with an error if the file isn't valid JSON or has an unknown key
or a value of the wrong type, so a typo isn't silently ignored.

## Environment Variables

`CHEWIE_CONFIG`

The path/filename of the configuration file, in place of
`~/.config/chewie/chewie.json`. Unlike the default, the file has to exist.

`CHEWIE_AI_PROVIDER`

Backend API to use. This can also be set on the command line with `--provider`.
Current valid values for "api" are: `ollama`, `openai`, `anthropic`,
`google`, `xai`, `deepseek`, `openrouter` and `copilot`.

`CHEWIE_CONTEXT_FILENAME`

Specify the path/filename of the context file to use for the query. The context
file stores the text chat history and the embeddings that are sent to the API
to provide context (conversation history). This can also be set with the
command line option `--context`. Using the command line option is preferable, as it
allows you to maintain separate focused threads of conversation with the AI.

`CHEWIE_MODEL`

Language model to use. The default model depends on the API:

- [`Ollama`](https://ollama.ai/): `"codellama:7b-instruct"`
- [`OpenAI`](https://platform.openai.com/docs/): `"gpt-5-mini"`
- [`Anthropic`](https://docs.anthropic.com/): `"claude-sonnet-5-5"`
- [`Google`](https://ai.google.dev/gemini-api/docs): `"gemini-3.5-flash"`
- [`xAI`](https://docs.x.ai/): `"grok-4.6"`
- [`DeepSeek`](https://api-docs.deepseek.com/): `"deepseek-flash"`
- [`OpenRouter`](https://openrouter.ai/docs): `"openrouter/auto"`
- [`Copilot`](https://docs.github.com/en/copilot): `"gpt-4.1"`

This can also be set with the command line option `--model`

`CHEWIE_AI_HOST`

URL of the API backend. So, if the API is accessed with
"http://localhost:11434/api/generate", for example, this is the
"http://localhost:11434" part. This can also be set with the command line
option `--host`

If this variable is not set and no url is given on the command line, then the
default url depends on the API:

`ollama` - If `OLLAMA_HOST` is set, that will be used. If not, then
`http://localhost:11434` is used.

`openai` - If `OPENAI_HOST` is set, that will be used. If not, then
`https://api.openai.com` is used.

`anthropic` - If `ANTHROPIC_HOST` is set, that will be used. If not, then
`https://api.anthropic.com` is used.

`google` - If `GOOGLE_HOST` is set, that will be used. If not, then
`https://generativelanguage.googleapis.com` is used.

`xai`, `deepseek`, `openrouter` - If `XAI_HOST`, `DEEPSEEK_HOST` or
`OPENROUTER_HOST` is set, that will be used. If not, then `https://api.x.ai`,
`https://api.deepseek.com` or `https://openrouter.ai/api` is used.

`copilot` - If `COPILOT_HOST` is set, that will be used. If not, then
`https://api.githubcopilot.com` is used. Copilot Business and Enterprise
accounts may need `https://api.business.githubcopilot.com` or
`https://api.enterprise.githubcopilot.com`.

`OPENAI_API_KEY`

This is required for using OpenAI. You will need an account and access token,
that should be assigned to this environment variable. Keep in mind, `OpenAI`
queries incur charges.

`ANTHROPIC_API_KEY`

This is required for using `anthropic`. Queries incur charges.

`GEMINI_API_KEY`

This is required for using `google`. `GOOGLE_API_KEY` is used if
`GEMINI_API_KEY` isn't set.

`XAI_API_KEY`, `DEEPSEEK_API_KEY`, `OPENROUTER_API_KEY`

These are required for using `xai`, `deepseek` and `openrouter`, respectively.

`COPILOT_GITHUB_TOKEN`, `GH_TOKEN`, `GITHUB_TOKEN`

`copilot` needs a GitHub token for an account with a Copilot subscription. The
first of these that is set is used. If none is set, the token saved by the
Copilot editor plugins in `~/.config/github-copilot/apps.json` (or
`hosts.json`) is used. The GitHub token is exchanged for a Copilot API token;
if GitHub won't exchange it, it's sent to Copilot as is. Tokens from
`gh auth login` may not be accepted, since Copilot only takes tokens from apps
it knows; signing in to Copilot in an editor such as VS Code, Vim or Neovim
gives one that works. Premium models count against your Copilot premium
request allowance.

## Building

You'll need libcurl and json-c development files installed. Check the Makefile.

Run `make` chewie.

Run `make debug=1` to build with debug info.

Run `make clean` to delete object files and executable.

Run `sudo make install` to install to /usr/local.

That will work for Arch linux. If libcurl and/or json-c aren't installed in
/usr/ or /usr/local, then you will need to use
`make CFLAGS="-I/path/to/libcurl/include" LDFLAGS="-L/path/to/libcurl/lib"`,
etc.

On Mac OS, the Homebrew and MacPorts (/opt/local) include and library paths
are picked up automatically, so a plain `make` works with either. To install
to your personal bin and sbin directories:
`make prefix="~/" install`

## Scripts

These scripts setup contexts for specific tasks. Mostly included for reference.
These will use whichever API is specified in the `CHEWIE_API` environment
variable (or `CHEWIE_AI_PROVIDER`, if `CHEWIE_API` isn't set). If neither is
set, `ollama` will be used. Re-run a script with `-s` after changing the API. The model used by the
script will depend on the API. For `openai`, generally `gpt-5-mini` will be
used, for `anthropic`, `claude-haiku-5-5`, for `google`, `gemini-3.5-flash`,
for `xai`, `grok-4.6`, for `deepseek`, `deepseek-flash`, for
`openrouter`, `openrouter/auto` and for `copilot`, `gpt-4.1`. For `ollama`, different models are used which are tuned to the task.

### chewie-chat

This is a simple shell script that lets you use `chewie` as a general-purpose
command-line chat bot. It accepts input, sends it to `chewie` and prints the
response, all in a loop. The input is subject to bash interpolation, so a file
can be included in the prompt:

```bash
You > The following is a bash script named "chewie-chat". Tell me what it does:
$(cat chewie-chat)
Chewie > This is a bash script called chewie-chat, which uses chewie to
implement a chat bot. It reads user input and passes it to chewie for
processing, then displays the response from chewie on the console. The loop
runs indefinitely until the user presses Ctrl-C or exits the program.
```

### eliza

`eliza` is an improved version of the '60's program
[ELIZA](https://en.wikipedia.org/wiki/ELIZA), which simulated a psychotherapy
session with the user. This version uses the `samantha-mistral:7b-text-q8_0`
language model for `ollama`, which has been trained for interpersonal
communications. `eliza` acts as a trusted friend that will give you advice.
Since the model `eliza` uses was trained as "samantha", `eliza` is confused
about her own name.

To use `eliza`, first run it with `eliza -s`. This will cause eliza to
initialize an `eliza-context.json` with a prompt that will help keep her on
target, though she does get a little over-verbose anyway. After that, you can
ask eliza for general advice.

For entertainment purposes only.

### qb

`qb` is an example script that provides a convenience command for querying
`chewie` about bash on Linux. It uses the `codellama:7b-instruct` for `ollama`
and the context file is specified as `~/.cache/chewie/qb-context.json`.

To use this script, first run it with `qb -s`. This will cause qb to initialize
`qb-context.json` with a prompt that will help keep `chewie` on-topic. After
that, you can use something like `qb "How do I find all .c files on my
system?"`. `qb` (`chewie`) will remember the conversation history and take it
into account when answering further questions. You can use this script as an
example for making other topic-specific scripts.

### qc

`qc` is an example script that provides a convenience command for querying
`chewie` about c programming on Linux. It uses the `codellama:7b-instruct` for
`ollama` and the context file is specified as
`~/.cache/chewie/qc-context.json`.

To use this script, first run it with `qc -s`. This will cause qcc to
initialize `qc-context.json` with a prompt that will help keep `chewie`
on-topic. After that, you can use something like `qc "What is the prototype for
the strcmp() function?"`. `qc` (`chewie`) will remember the conversation
history and take it into account when answering further questions. You can use
this script as an example for making other topic-specific scripts.

### qg

`qg` is an example script that provides a convenience command for querying
`chewie` about git usage. It uses the `codellama:7b-instruct` on `ollama` and
the context file is specified as `~/.cache/chewie/qg-context.json`.

To use this script, first run it with `qg -s`. This will cause `qg` to
initialize `qg-context.json` with a prompt that will help keep `chewie`
on-topic. After that, you can use something like `qg "What is rebasing?"`. `qg`
(`chewie`) will remember the conversation history and take it into account when
answering further questions. You can use this script as an example for making
other topic-specific scripts.

## Hacking

chewie uses libcurl and json-c to interact with the AI provider APIs. Queries
and embeddings requests are packaged up into a JSON object that is sent via
curl to the provider API, responses are returned in JSON. Since json-c is
there, chewie also uses it for other areas. Context file information is
maintained in a JSON object. When command line options are parsed, those
generate configuration and action data that is stored in the settings JSON
object and the actions JSON object. After the command line is parsed, the
actions that were stored in the actions object are executed. The settings
object is used while executing actions to get things like the AI provider URL,
model name, etc.
