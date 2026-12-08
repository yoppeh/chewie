#!/bin/bash
#
# qc 
#
# script that uses chewie to implement a c-specific chat bot.
#

# API selection: CHEWIE_API, then CHEWIE_AI_PROVIDER, then ollama.
CHEWIE_API="${CHEWIE_API:-${CHEWIE_AI_PROVIDER:-ollama}}"
case "$CHEWIE_API" in
openai)
    QC_MODEL="gpt-3.5-turbo"
    CHEWIE_AIP=(--provider=openai)
    ;;
anthropic)
    QC_MODEL="claude-haiku-5-5"
    CHEWIE_AIP=(--provider=anthropic)
    ;;
google)
    QC_MODEL="gemini-3.5-flash"
    CHEWIE_AIP=(--provider=google)
    ;;
xai)
    QC_MODEL="grok-4.6"
    CHEWIE_AIP=(--provider=xai)
    ;;
deepseek)
    QC_MODEL="deepseek-v4-flash"
    CHEWIE_AIP=(--provider=deepseek)
    ;;
openrouter)
    QC_MODEL="openrouter/auto"
    CHEWIE_AIP=(--provider=openrouter)
    ;;
copilot)
    QC_MODEL="gpt-5-mini"
    CHEWIE_AIP=(--provider=copilot)
    ;;
*)
    CHEWIE_API="ollama"
    QC_MODEL="codellama:7b-instruct"
    CHEWIE_AIP=(--provider=ollama)
    ;;
esac

QC_CONTEXT_PATH=~/.cache/chewie
QC_CONTEXT=$QC_CONTEXT_PATH/qc-context.json

if [ "$1" == "-h" ] ; then
    echo "Usage: qc [options]"
    echo "Options:"
    echo "  -h  Display this help message."
    echo "  -s  Setup (or reset) qc."
    exit 0
fi

if [ "$1" == "-s" ] ; then
    echo "Setting up chewie... "
    mkdir -p $QC_CONTEXT_PATH
    echo "Using model \"$QC_MODEL\""
    echo "Using API \"$CHEWIE_API\""
    echo "Using context file \"$QC_CONTEXT\""
    chewie "${CHEWIE_AIP[@]}" -r -u --context="$QC_CONTEXT" > /dev/null
    chewie "${CHEWIE_AIP[@]}" -u --context="$QC_CONTEXT" --model="$QC_MODEL" --system="You are an intelligent assistant helping me write computer programs in the C language on Linux. All of your responses should be in the context of using the C programming language on Linux. If you do not know the answer to a question, just say \"I don't know\"." > /dev/null
    echo "done!"
    exit 0
fi

echo "$*" | chewie "${CHEWIE_AIP[@]}" --context="$QC_CONTEXT" --model="$QC_MODEL"
