# minqlxtended - Extends Quake Live's dedicated server with extra functionality and scripting.
# Copyright (C) 2015 Mino <mino@minomino.org>
# Copyright (C) 2022-2026 Thomas Jones <me@thomasjones.id.au>

# This file is part of minqlxtended.

# minqlxtended is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.

# minqlxtended is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.

# You should have received a copy of the GNU General Public License
# along with minqlxtended. If not, see <http://www.gnu.org/licenses/>.

from __future__ import annotations

import minqlxtended
import difflib
import inspect
import logging
from typing import Any, Callable, override

from ._enums import Priority, Return

__all__ = (
    "EVENT_DISPATCHERS",
    "EventDispatcher",
    "EventDispatcherManager",
)

# EVENTS

def _handler_parameters(callable_):
    """The parameter names *callable_* takes, or None if they can't be determined.

    None means "don't check": builtins and some C callables have no introspectable
    signature, and a handler with ``*args`` or ``**kwargs`` accepts whatever it is passed.
    """
    try:
        parameters = list(inspect.signature(callable_).parameters.values())
    except (TypeError, ValueError):
        return None

    for parameter in parameters:
        if parameter.kind in (parameter.VAR_POSITIONAL, parameter.VAR_KEYWORD):
            return None

    return [parameter.name for parameter in parameters]


def _check_handler_signature(handler, expected, description, hint=""):
    """Refuse a handler that cannot be called with what it will be passed.

    Without this the mismatch surfaces as a TypeError the first time the event fires.

    :param handler: The handler being registered.
    :param expected: The parameter names it will be passed, in order. None skips the check.
    :type expected: list
    :param description: What is doing the passing, for the message.
    :type description: str
    :param hint: Appended to the message. Where to look, when there is somewhere to look.
    :type hint: str
    :raises: TypeError
    """
    if expected is None:
        return

    try:
        signature = inspect.signature(handler)
    except (TypeError, ValueError):
        return

    try:
        signature.bind(*([None] * len(expected)))
    except TypeError:
        plural = "" if len(expected) == 1 else "s"
        names = ", ".join(expected) or "none"
        where = getattr(handler, "__qualname__", repr(handler))
        raise TypeError(
            f"{description} passes {len(expected)} argument{plural} ({names}), which handler "
            f"'{where}{signature}' cannot accept.{' ' + hint if hint else ''}") from None


class EventDispatcher:
    """The base event dispatcher. Each event should inherit this and provides a way
    to hook into events by registering an event handler.

    """
    name: str = ""
    no_debug = ("frame", "set_configstring", "stats", "server_command", "death", "kill", "command",
                "console_print", "damage", "weapon_fired", "cvar_changed", "item_touch",
                "damage_applied", "player_think")
    need_zmq_stats_enabled = False

    gated_handler: str | None = None
    gated_dispatch_fn: str | None = None

    def __init__(self):
        self.name = type(self).name
        self.plugins = {}
        # The position each plugin name first hooked this event, kept for the dispatcher's
        # lifetime, so a reloaded plugin keeps its slot within its priority level.
        self._plugin_order = {}
        self._handler_chain = ()
        # Gated events start disarmed. register_handlers() skips them, so the engine slot
        # is NULL until the first hook arrives.
        self._gate_armed = False
        self._no_debug = self.name in self.no_debug
        # What this event passes its handlers, read off its own dispatch(). None for a
        # dispatcher that doesn't override dispatch.
        self._handler_params = _handler_parameters(type(self).dispatch)
        if self._handler_params:
            self._handler_params = self._handler_params[1:]  # drop `self`
        # Handlers already warned about an unrecognised return value, so a chat filter
        # returning one does not warn per message. Cleared when the chain is rebuilt, so a
        # reloaded plugin is told again.
        self._warned_returns = set()
        # Per-dispatch state, saved and restored by dispatch() so a re-entering handler
        # cannot clobber the dispatch it interrupted.
        self.args = ()
        self.kwargs = {}
        self.return_value = True

    def dispatch(self, *args, **kwargs):
        """Calls all the handlers that have been registered when hooking this event.

        Subclasses override this with explicit arguments and call ``super().dispatch()``.

        Handlers have several options for return values that can affect the flow:
            - minqlxtended.Return.NONE or None -- Continue execution normally.
            - minqlxtended.Return.STOP -- Stop any further handlers from being called.
            - minqlxtended.Return.STOP_EVENT -- Let handlers process it, but stop the event
                at the engine-level.
            - minqlxtended.Return.STOP_ALL -- Stop handlers **and** the event.
            - Any other value -- Passed on to :func:`self.handle_return`, which warns about
                the unknown value. Override it to give an event its own return values.

        :param args: Any arguments.
        :param kwargs: Any keyword arguments.

        """
        prev_args = self.args
        prev_kwargs = self.kwargs
        prev_return_value = self.return_value

        self.args = args
        self.kwargs = kwargs
        if not self._no_debug:
            logger = minqlxtended.get_logger()
            if logger.isEnabledFor(logging.DEBUG):
                dbgstr = f"{self.name}{args}"
                if len(dbgstr) > 100:
                    dbgstr = dbgstr[0:99] + ")"
                logger.debug(dbgstr)

        self.return_value = True
        try:
            for plugin, handler in self._handler_chain:
                try:
                    res = handler(*self.args, **self.kwargs)
                    if res == Return.NONE or res is None:
                        continue
                    elif res == Return.STOP:
                        return self.return_value
                    elif res == Return.STOP_EVENT:
                        self.return_value = False
                    elif res == Return.STOP_ALL:
                        return False
                    else: # Got an unknown return value.
                        return_handler = self.handle_return(handler, res)
                        if return_handler is not None:
                            return return_handler
                except:
                    minqlxtended.log_exception(plugin)
                    continue

            return self.return_value
        finally:
            self.args = prev_args
            self.kwargs = prev_kwargs
            self.return_value = prev_return_value

    def _rebuild_chain(self):
        """Rebuilds the flattened (plugin, handler) snapshot iterated by :meth:`dispatch`.
        Must be called whenever self.plugins is mutated. The immutable snapshot also
        keeps a dispatch in progress safe from hooks being added or removed mid-event.
        """
        for plugin in self.plugins:
            if plugin not in self._plugin_order:
                self._plugin_order[plugin] = len(self._plugin_order)
        order = sorted(self.plugins, key=self._plugin_order.__getitem__)

        chain = []
        for priority in Priority:
            for plugin in order:
                for handler in self.plugins[plugin][priority]:
                    chain.append((plugin, handler))
        self._handler_chain = tuple(chain)
        self._warned_returns.clear()
        self._update_gate(bool(chain))

    def _update_gate(self, wanted):
        """Arm or disarm the engine handler slot for a gated event, if this is one.

        The only place the gate moves. :meth:`add_hook` and :meth:`remove_hook` both reach
        it through :meth:`_rebuild_chain`, so no 0<->1 crossing escapes.
        """
        if self.gated_handler is None or wanted == self._gate_armed:
            return

        handler = getattr(minqlxtended._handlers, self.gated_dispatch_fn) if wanted else None
        minqlxtended.register_handler(self.gated_handler, handler)
        self._gate_armed = wanted

    def handle_return(self, handler: Callable[..., Any], value: Any) -> Any:
        """Handle an unknown return value.

        Anything but None stops the event and is passed on to the C-level handlers.
        Override this to give an event its own return values. Editing *self.args* and
        *self.kwargs* changes what later handlers are passed, and *self.return_value* is
        what reaches the C-level handler if the event is not stopped.
        """
        name = getattr(handler, "__qualname__", repr(handler))
        if name in self._warned_returns:
            return

        self._warned_returns.add(name)
        minqlxtended.get_logger().warning(
            "Handler '%s' returned a bare %r for '%s', which this event does not "
            "understand. Return None (or Return.NONE) to do nothing, Return.STOP_EVENT "
            "to cancel the event, or Return.STOP_ALL for both.",
            name, value, self.name)

    def add_hook(self, plugin: str, handler: Callable[..., Any],
                 priority: int = Priority.NORMAL) -> None:
        """Hook the event, so the handler is called with the event's arguments whenever it
        takes place.

        :param plugin: The name of the plugin that's hooking the event.
        :type plugin: str
        :param handler: The handler to be called when the event takes place.
        :type handler: callable
        :param priority: The priority of the hook. Determines the order the handlers are called in.
        :type priority: minqlxtended.Priority
        :raises: ValueError

        """
        if priority not in Priority:
            levels = ", ".join(p.name for p in Priority)
            raise ValueError(f"'{priority}' is an invalid priority level. Valid levels are {levels}.")

        if self.need_zmq_stats_enabled and not bool(int(minqlxtended.require_cvar("zmq_stats_enable"))):
            raise AssertionError(f"{self.name} hook requires zmq_stats_enabled cvar to have nonzero value")

        _check_handler_signature(
            handler, self._handler_params, f"Event '{self.name}'",
            "Several event signatures changed. See the upgrade notes in README.md.")

        if plugin not in self.plugins:
            # One list per priority level, indexed by the Priority value.
            self.plugins[plugin] = tuple([] for _ in Priority)
        else:
            # Check if we've already registered this handler.
            for i in range(len(self.plugins[plugin])):
                for hook in self.plugins[plugin][i]:
                    if handler == hook:
                        raise ValueError("The event has already been hooked with the same handler and priority.")

        self.plugins[plugin][priority].append(handler)
        self._rebuild_chain()

    def remove_hook(self, plugin: str, handler: Callable[..., Any],
                    priority: int = Priority.NORMAL) -> None:
        """Removes a hooked event.

        :param plugin: The plugin that hooked the event.
        :type plugin: minqlxtended.Plugin
        :param handler: The handler used when hooked.
        :type handler: callable
        :param priority: The priority of the hook when hooked.
        :type priority: minqlxtended.Priority
        :raises: ValueError
        """

        if plugin in self.plugins:
            for hook in self.plugins[plugin][priority]:
                if handler == hook:
                    self.plugins[plugin][priority].remove(handler)
                    self._rebuild_chain()
                    return

        raise ValueError("The event has not been hooked with the handler provided")

class EventDispatcherManager:
    """Holds all the event dispatchers and provides a way to access the dispatcher
    instances by accessing it like a dictionary using the event name as a key.
    Only one dispatcher can be used per event.

    """
    def __init__(self):
        self._dispatchers = {}

    def _suggest(self, key):
        """Event names a plugin author plausibly meant by *key*, best first."""
        key = str(key)
        parts = set(key.split("_"))
        suggestions = [name for name in self._dispatchers
                       if name in key or set(name.split("_")) <= parts]
        suggestions.sort(key=len, reverse=True)

        for name in difflib.get_close_matches(key, self._dispatchers, n=3):
            if name not in suggestions:
                suggestions.append(name)

        return suggestions[:3]

    def __getitem__(self, key):
        try:
            return self._dispatchers[key]
        except KeyError:
            # A plain dict KeyError names the event you typed
            suggestions = self._suggest(key)
            names = " or ".join(f"'{s}'" for s in suggestions)
            hint = f" Did you mean {names}?" if suggestions else ""
            raise KeyError(f"Unknown event '{key}'.{hint} See minqlxtended.EVENT_DISPATCHERS for "
                           f"all {len(self._dispatchers)} of them.") from None

    def __contains__(self, key):
        return key in self._dispatchers

    def __iter__(self):
        return iter(self._dispatchers)

    def __len__(self):
        return len(self._dispatchers)

    def keys(self):
        """The name of every registered event."""
        return self._dispatchers.keys()

    def items(self):
        """Every ``(name, dispatcher)`` pair."""
        return self._dispatchers.items()

    def values(self):
        """Every registered dispatcher."""
        return self._dispatchers.values()

    def remove_all_hooks(self, plugin_name: str) -> int:
        """Drop every hook registered under *plugin_name*, across every event.

        For unwinding a plugin that failed partway through construction. Its hooks are live
        by then and nothing else can reach them, so loading it again would stack a second
        set on top.

        :param plugin_name: The plugin's name, as :attr:`minqlxtended.Plugin.name` gives it.
        :type plugin_name: str
        :returns: int -- how many hooks were removed.

        """
        removed = 0
        for dispatcher in self._dispatchers.values():
            handlers = dispatcher.plugins.pop(plugin_name, None)
            if handlers is None:
                continue

            removed += sum(len(by_priority) for by_priority in handlers)
            dispatcher._rebuild_chain()

        return removed

    def add_dispatcher(self, dispatcher: type["EventDispatcher"]) -> None:
        if dispatcher.name in self:
            raise ValueError("Event name already taken.")
        elif not issubclass(dispatcher, EventDispatcher):
            raise ValueError("Cannot add an event dispatcher not based on EventDispatcher.")

        self._dispatchers[dispatcher.name] = dispatcher()

    def remove_dispatcher(self, dispatcher: type["EventDispatcher"]) -> None:
        if dispatcher.name not in self:
            raise ValueError("Event name not found.")

        del self._dispatchers[dispatcher.name]

    def remove_dispatcher_by_name(self, event_name: str) -> None:
        if event_name not in self:
            raise ValueError("Event name not found.")

        del self._dispatchers[event_name]

# EVENT DISPATCHERS

class ConsolePrintDispatcher(EventDispatcher):
    """Event that goes off whenever the console prints something, including
    those with :func:`minqlxtended.console_print`.

    """
    name = "console_print"

    @override
    def dispatch(self, text):
        return super().dispatch(text)

    @override
    def handle_return(self, handler, value):
        """If a string was returned, continue execution, but we edit the
        string that's being printed along the chain of handlers.

        """
        if isinstance(value, str):
            self.args = (value,)
            self.return_value = value
        else:
            return super().handle_return(handler, value)

class CommandDispatcher(EventDispatcher):
    """Event that goes off when a command is executed. This can be used
    to for instance keep a log of all the commands admins have used.

    ``caller`` is the player who ran it. From the server console it's a
    :class:`minqlxtended.RconDummyPlayer`, whose ``steam_id`` is the owner's. ``command`` is the
    :class:`minqlxtended.Command` object that matched. ``args`` is the raw line as typed,
    prefix and command name included; the vote events use the same parameter name for the
    argument tail with the name stripped.

    """
    name = "command"

    @override
    def dispatch(self, caller, command, args):
        return super().dispatch(caller, command, args)

class ClientCommandDispatcher(EventDispatcher):
    """Event that triggers with any client command. This overlaps with
    other events, such as "chat".

    The handler chain runs before the command invoker sees the line, so a handler here
    can cancel a ``!command`` outright or rewrite the text the parser reads. This is the
    event to hook to gate commands typed into chat, since "chat" runs its handlers after
    the command has already executed.

    """
    name = "client_command"

    @override
    def dispatch(self, player, cmd):
        ret = super().dispatch(player, cmd)
        if ret is False:
            return False

        # A handler may have rewritten the command. handle_return stores the edit in the
        # return value as well as self.args, which is only valid mid-dispatch.
        if isinstance(ret, str):
            cmd = ret

        if minqlxtended.COMMANDS.handle_input(player, cmd, minqlxtended.ClientCommandChannel(player)) is False:
            return False

        return ret

    @override
    def handle_return(self, handler, value):
        """If a string was returned, continue execution, but we edit the
        command that's being executed along the chain of handlers.

        """
        if isinstance(value, str):
            player, cmd = self.args
            self.args = (player, value)
            self.return_value = value
        else:
            return super().handle_return(handler, value)

class ServerCommandDispatcher(EventDispatcher):
    """Event that triggers with any server command sent by the server,
    including :func:`minqlxtended.send_server_command`. Can be cancelled.

    """
    name = "server_command"

    @override
    def dispatch(self, player, cmd):
        return super().dispatch(player, cmd)

    @override
    def handle_return(self, handler, value):
        """If a string was returned, continue execution, but we edit the
        command that's being sent along the chain of handlers.

        """
        if isinstance(value, str):
            player, cmd = self.args
            self.args = (player, value)
            self.return_value = value
        else:
            return super().handle_return(handler, value)

class FrameEventDispatcher(EventDispatcher):
    """Event that triggers every frame. Cannot be cancelled.

    """
    name = "frame"

    @override
    def dispatch(self):
        return super().dispatch()

class SetConfigstringDispatcher(EventDispatcher):
    """Event that triggers when the server tries to set a configstring. You can
    stop this event and use :func:`minqlxtended.set_configstring` to modify it, but a
    more elegant way to do it is simply returning the new configstring in
    the handler, and the modified one will go down the plugin chain instead.

    """
    name = "set_configstring"

    @override
    def dispatch(self, index, value):
        return super().dispatch(index, value)

    @override
    def handle_return(self, handler, value):
        """If a string was returned, continue execution, but we edit the
        configstring to the returned string. This allows multiple handlers
        to edit the configstring along the way before it's actually
        set by the QL engine.

        """
        if isinstance(value, str):
            index, old_value = self.args
            self.args = (index, value)
            self.return_value = value
        else:
            return super().handle_return(handler, value)

class ChatEventDispatcher(EventDispatcher):
    """Event that triggers with the "say" command. If the handler cancels it,
    the message will also be cancelled.

    Private messages raise it too. ``recipient`` is the player who was told, or None for
    anything said openly; ``channel`` addresses the *speaker* either way, since this is
    also where `!commands` are read from and a command must answer whoever typed it.

    Commands go first. A ``!command`` has already run and replied by the time any chat
    handler is called, so a handler here can neither cancel it nor rewrite the text the
    parser read; hook "client_command" or "command" for that. A command returning
    ``Return.STOP_EVENT`` or ``Return.STOP_ALL`` also stops this event.

    """
    name = "chat"

    @override
    def dispatch(self, player, msg, channel, recipient=None):
        ret = minqlxtended.COMMANDS.handle_input(player, msg, channel)
        if ret is False: # Stop event if told to.
            return False

        return super().dispatch(player, msg, channel, recipient)


class UnloadDispatcher(EventDispatcher):
    """Event that triggers whenever a plugin is unloaded. Cannot be cancelled."""
    name = "unload"

    @override
    def dispatch(self, plugin):
        return super().dispatch(plugin)

class PlayerConnectDispatcher(EventDispatcher):
    """Event that triggers whenever a player tries to connect. If the event
    is not stopped, it will let the player connect as usual. If it is stopped
    it will either display a generic ban message, or whatever string is returned
    by the handler.

    ``is_bot`` is the engine's own flag. **Prefer it to ``player.is_bot`` in a handler for
    this event.** This fires before the game module's ``ClientConnect`` has run, so the
    ``SVF_BOT`` bit ``Player.is_bot`` reads is unset and reports every bot as a human.
    """
    name = "player_connect"

    @override
    def dispatch(self, player, is_bot):
        return super().dispatch(player, is_bot)

    @override
    def handle_return(self, handler, value):
        """If a string was returned, stop execution of event, disallow
        the player from connecting, and display the returned string as
        a message to the player trying to connect.

        """
        if isinstance(value, str):
            return value
        else:
            return super().handle_return(handler, value)

class PlayerLoadedDispatcher(EventDispatcher):
    """Event that triggers whenever a player connects *and* finishes loading.
    This means it'll trigger later than the "X connected" messages in-game,
    and it will also trigger when a map changes and players finish loading it.

    """
    name = "player_loaded"

    @override
    def dispatch(self, player):
        return super().dispatch(player)

class PlayerDisconnectDispatcher(EventDispatcher):
    """Event that triggers whenever a player disconnects. Cannot be cancelled."""
    name = "player_disconnect"

    @override
    def dispatch(self, player, reason):
        return super().dispatch(player, reason)

class PlayerSpawnDispatcher(EventDispatcher):
    """Event that triggers when a player spawns. Cannot be cancelled."""
    name = "player_spawn"

    @override
    def dispatch(self, player):
        return super().dispatch(player)

class StatsDispatcher(EventDispatcher):
    """Event that triggers whenever the server sends stats over ZMQ."""
    name = "stats"
    need_zmq_stats_enabled = True

    @override
    def dispatch(self, stats):
        return super().dispatch(stats)

class VoteCalledDispatcher(EventDispatcher):
    """Event that goes off whenever a player tries to call a vote. Note that
    this goes off even if it's a vote command that is invalid. Use vote_started
    if you only need votes that actually go through. Use this one for custom votes.

    """
    name = "vote_called"

    @override
    def dispatch(self, player, vote, args):
        res = super().dispatch(player, vote, args)
        if res is False:
            return False

        consumed = minqlxtended.CUSTOM_VOTES.dispatch(player, vote, args)
        if consumed is not None:
            return consumed

        return res

class VoteStartedDispatcher(EventDispatcher):
    """Event that goes off whenever a vote starts. ``caller`` is None when the engine
    started the vote itself, or when :meth:`minqlxtended.Plugin.callvote` was given no
    caller.
    """
    name = "vote_started"

    @override
    def dispatch(self, caller, vote, args):
        return super().dispatch(caller, vote, args)

class VoteEndedDispatcher(EventDispatcher):
    """Event that goes off whenever a vote either passes or fails."""
    name = "vote_ended"

    @override
    def dispatch(self, votes, vote, args, passed):
        return super().dispatch(votes, vote, args, passed)

class VoteDispatcher(EventDispatcher):
    """Event that goes off whenever someone tries to vote either yes or no."""
    name = "vote"

    @override
    def dispatch(self, player, yes):
        return super().dispatch(player, yes)

class GameCountdownDispatcher(EventDispatcher):
    """Event that goes off when the countdown before a game starts."""
    name = "game_countdown"

    @override
    def dispatch(self):
        return super().dispatch()

class GameStartDispatcher(EventDispatcher):
    """Event that goes off when a game starts."""
    name = "game_start"

    @override
    def dispatch(self):
        return super().dispatch()

class GameEndDispatcher(EventDispatcher):
    """Event that goes off when a game ends. ``aborted`` is True when the match stopped
    without a result: a forfeit, or an admin ending it. A map change or map_restart during
    a game doesn't fire it; ``new_game`` follows both.

    Scores and per-player stats are not passed: read them off :class:`minqlxtended.Game`
    and :attr:`minqlxtended.Player.expanded_stats`, which are live at the time this fires.
    """
    name = "game_end"

    @override
    def dispatch(self, aborted):
        return super().dispatch(aborted)

class RoundCountdownDispatcher(EventDispatcher):
    """Event that goes off when the countdown before a round starts."""
    name = "round_countdown"

    @override
    def dispatch(self, round_number):
        return super().dispatch(round_number)

class RoundStartDispatcher(EventDispatcher):
    """Event that goes off when a round starts."""
    name = "round_start"

    @override
    def dispatch(self, round_number):
        return super().dispatch(round_number)

class RoundEndDispatcher(EventDispatcher):
    """Event that goes off when a round ends. ``round_number`` uses the same numbering as
    :class:`RoundStartDispatcher`, ``winning_team`` is a team name or None on a draw, and
    ``time`` is how long the round lasted, in milliseconds.
    """
    name = "round_end"

    @override
    def dispatch(self, round_number, winning_team, time):
        return super().dispatch(round_number, winning_team, time)

class TeamSwitchDispatcher(EventDispatcher):
    """For when a player switches teams. If cancelled,
    simply put the player back in the old team.

    If possible, consider using team_switch_attempt for a cleaner
    solution if you need to cancel the event."""
    name = "team_switch"

    @override
    def dispatch(self, player, old_team, new_team):
        return super().dispatch(player, old_team, new_team)

class TeamSwitchAttemptDispatcher(EventDispatcher):
    """For when a player attempts to join a team. Prevents the switch when cancelled.

    Comes from the SetTeam hook, so it fires for admin puts, duel-queue promotion and
    follow-cycling as well as for a player typing `team X`.

    ``new_team`` is the team being asked for, with no promise it's granted. The Join Match
    button sends "any", meaning "pick one"; SetTeam ignores `red`/`blue` and picks a team
    itself while the level is in warmup, and refuses outright when the arena or team is
    full or the teams would go out of balance. Hook ``team_switch`` for what happened.

    ``target`` is SetTeam's raw argument, and the only way to tell `follow1`/`follow2`
    (both of which land on spectator) from an ordinary spectate.

    """
    name = "team_switch_attempt"

    @override
    def dispatch(self, player, old_team, new_team, target):
        return super().dispatch(player, old_team, new_team, target)

class MapDispatcher(EventDispatcher):
    """Event that goes off when a map is loaded, even if the same map is loaded again."""
    name = "map"

    @override
    def dispatch(self, mapname, factory):
        return super().dispatch(mapname, factory)

class NewGameDispatcher(EventDispatcher):
    """Event that goes off when the game module is initialized. This happens when new maps are loaded,
    a game is aborted, a game ends but stays on the same map, or when the game itself starts.

    """
    name = "new_game"

    @override
    def dispatch(self):
        return super().dispatch()

class KillDispatcher(EventDispatcher):
    """Event that goes off when one player kills another. Suicides and deaths caused by
    the map don't raise it; hook ``death`` for those. ``mod`` is the means of death as a
    :class:`minqlxtended.MeansOfDeath`, e.g. ``MeansOfDeath.GAUNTLET``.
    """
    name = "kill"

    @override
    def dispatch(self, victim, killer, mod):
        return super().dispatch(victim, killer, mod)

class DeathDispatcher(EventDispatcher):
    """Event that goes off when someone dies, however it happened. ``killer`` is None when
    no one was responsible (lava, a trigger_hurt, falling) and is the victim themselves on
    a suicide.
    """
    name = "death"

    @override
    def dispatch(self, victim, killer, mod):
        return super().dispatch(victim, killer, mod)

class WeaponFiredDispatcher(EventDispatcher):
    """Event that goes off every time a player fires a weapon.

    ``weapon`` is a :class:`minqlxtended.Weapon`, and None if the engine named one this
    build doesn't know. Ask the member for :attr:`~minqlxtended.Weapon.short` if you want
    the abbreviation. Raised after the shot, so it can't be cancelled.

    Like ``damage``, this event is **gated**: the engine doesn't call into Python for it
    until something hooks it. Roughly twenty a second per player with the lightning gun,
    so keep handlers cheap.

    """
    name = "weapon_fired"
    gated_handler = "weapon_fired"
    gated_dispatch_fn = "handle_weapon_fired"

    @override
    def dispatch(self, player, weapon):
        return super().dispatch(player, weapon)

class ObjectiveDispatcher(EventDispatcher):
    """Event that goes off when a player's objective counter goes up: a flag capture, a
    return, an assist or a defend.

    Derived from the frame poll off ``pers.team_state``, so it catches these however the
    game module awarded them.

    ``kind`` is always a :class:`minqlxtended.Objective`, and
    :attr:`~minqlxtended.Objective.UNKNOWN` if the engine named a counter this build
    doesn't know. ``count`` is the counter's new total, so it's the same number the
    scoreboard shows.

    """
    name = "objective"

    @override
    def dispatch(self, player, kind, count):
        return super().dispatch(player, kind, count)

class DamageDispatcher(EventDispatcher):
    """Event that goes off every time a player takes damage, from any source.

    ``attacker`` is None when no client was responsible (lava, a trigger_hurt, falling) and
    is the target themselves on self-damage. ``dflags`` is a raw bitfield of
    :class:`minqlxtended.DamageFlag` and ``mod`` the means of death as a
    :class:`minqlxtended.MeansOfDeath`.

    Raised after the damage has been applied, so the target's health already reflects it.
    Can't be cancelled: the engine applies armour, powerups and scoring internally.

    This event is **gated**: the engine doesn't call into Python for it at all until
    something hooks it. It fires more often than any other event, so keep handlers cheap,
    and hook ``death`` instead where that will do.

    """
    name = "damage"
    gated_handler = "damage"
    gated_dispatch_fn = "handle_player_damage"

    @override
    def dispatch(self, target, attacker, damage, dflags, mod):
        return super().dispatch(target, attacker, damage, dflags, mod)

class CvarChangedDispatcher(EventDispatcher):
    """Event that goes off when a write changes a cvar's live value, whoever wrote it: the
    console, the game module, a vote, or a plugin.

    ``new_value`` is the text the engine kept, so a range-flagged cvar reports what it was
    clamped to. No event fires for a cvar's creation, for a write that left the value as it
    was, or for an unforced write to a latched cvar. The ``new_game`` refresh picks those
    up.

    Raised after the write, so it can't be cancelled, and always on the game thread; a
    write made off the main thread is re-raised on the next frame. Gated like ``damage``.

    """
    name = "cvar_changed"
    gated_handler = "cvar_changed"
    gated_dispatch_fn = "handle_cvar_changed"

    @override
    def dispatch(self, name, old_value, new_value):
        return super().dispatch(name, old_value, new_value)

class UserinfoDispatcher(EventDispatcher):
    """Event for clients changing their userinfo.

    ``changed`` is only the keys whose values differ from what the player had.
    ``infostring`` is the whole thing the client sent, for the cases where the diff isn't
    enough: spotting a key being removed, say, or logging what actually arrived.

    Returning a dict rewrites the change. Those are merged across handlers, so two plugins
    editing different keys both take effect and ``changed`` grows to include what earlier
    handlers asked for.

    """
    name = "userinfo"

    @override
    def dispatch(self, player, changed, infostring):
        return super().dispatch(player, changed, infostring)

    @override
    def handle_return(self, handler, value):
        """Takes a returned dictionary and applies it to the current userinfo.

        Merged into what's already there, so two plugins changing different keys both take
        effect and later handlers see every key that changed.

        """
        if isinstance(value, dict):
            player, changed, infostring = self.args
            merged = dict(changed)
            merged.update(value)
            self.args = (player, merged, infostring)
            self.return_value = merged
        else:
            return super().handle_return(handler, value)

class KamikazeUseDispatcher(EventDispatcher):
    """Event that goes off when player uses kamikaze item."""
    name = "kamikaze_use"

    @override
    def dispatch(self, player):
        return super().dispatch(player)

class KamikazeExplodeDispatcher(EventDispatcher):
    """Event that goes off when kamikaze explodes."""
    name = "kamikaze_explode"

    @override
    def dispatch(self, player, is_used_on_demand):
        return super().dispatch(player, is_used_on_demand)


class ItemPickupDispatcher(EventDispatcher):
    """Event that goes off when a player picks an item up. Only successful pickups raise
    it, rather than on every touch of an item trigger. ``item_name`` is the entity classname, e.g.
    "item_armor_body" or "weapon_rocketlauncher".

    """
    name = "item_pickup"

    @override
    def dispatch(self, player, item_name):
        return super().dispatch(player, item_name)


class ItemTouchDispatcher(EventDispatcher):
    """Event that goes off whenever a player touches an item, before the game decides whether
    it's a pickup. ``entity`` is the item's :class:`minqlxtended.Entity`.

    Most touches aren't pickups: a player standing on an item they can't take touches it
    again and again, so hook ``item_pickup`` for pickups. Returning
    :attr:`~minqlxtended.Return.STOP_EVENT` or :attr:`~minqlxtended.Return.STOP_ALL` keeps
    the touch from the game, and the item stays where it is.

    Like ``damage``, this event is **gated**: the engine doesn't call into Python for it
    until something hooks it. Keep handlers cheap.

    """
    name = "item_touch"
    gated_handler = "item_touch"
    gated_dispatch_fn = "handle_item_touch"

    @override
    def dispatch(self, player, entity):
        return super().dispatch(player, entity)


class DamageAppliedDispatcher(EventDispatcher):
    """Event that goes off when a hit takes health or armor off a player, with how much of
    each. ``damage`` reports what the hit was worth going in; this is what was left of it
    after armor, powerups, team protection and the gametype had their say. A hit that took
    nothing raises nothing.

    ``health_lost`` runs past the health the player had when the hit killed them, and either
    figure is negative for a hit that gave some back. ``attacker``, ``dflags`` and ``mod``
    are as ``damage`` has them. Can't be cancelled. **Gated**, and as busy as ``damage``.

    """
    name = "damage_applied"
    gated_handler = "damage_applied"
    gated_dispatch_fn = "handle_damage_applied"

    @override
    def dispatch(self, target, attacker, health_lost, armor_lost, dflags, mod):
        return super().dispatch(target, attacker, health_lost, armor_lost, dflags, mod)


class PlayerThinkDispatcher(EventDispatcher):
    """Event that goes off for every movement command the server runs for a player, after
    the game has run it. ``cmd`` is a :class:`minqlxtended.UserCommand`.

    A client sends one of these per rendered frame, up to 125 a second each, and bots send
    theirs too. **Gated**, and the busiest event there is: a handler that does more than
    read a field or two will cost the server frames. Can't be cancelled.

    """
    name = "player_think"
    gated_handler = "player_think"
    gated_dispatch_fn = "handle_player_think"

    @override
    def dispatch(self, player, cmd):
        return super().dispatch(player, cmd)


class InactivityWarningDispatcher(EventDispatcher):
    """Event that goes off when the game is about to warn a player that they will be removed
    for inactivity in ``seconds`` seconds (``g_inactivityWarning``).

    Returning :attr:`~minqlxtended.Return.STOP_EVENT` or
    :attr:`~minqlxtended.Return.STOP_ALL` keeps the warning back and restarts the player's
    timer from zero. **Gated**.

    """
    name = "inactivity_warning"
    gated_handler = "inactivity_warning"
    gated_dispatch_fn = "handle_inactivity_warning"

    @override
    def dispatch(self, player, seconds):
        return super().dispatch(player, seconds)


class InactivityKickDispatcher(EventDispatcher):
    """Event that goes off when a player has been idle for ``g_inactivity`` seconds and the
    game is about to act on it: a move to the spectators, or a drop from the server with
    ``g_dropInactive`` set.

    Returning :attr:`~minqlxtended.Return.STOP_EVENT` or
    :attr:`~minqlxtended.Return.STOP_ALL` stops that and restarts the player's timer from
    zero. **Gated**.

    """
    name = "inactivity_kick"
    gated_handler = "inactivity_kick"
    gated_dispatch_fn = "handle_inactivity_kick"

    @override
    def dispatch(self, player):
        return super().dispatch(player)


class SpectateChangeDispatcher(EventDispatcher):
    """Event that goes off when who a player is watching changes. ``previous`` and
    ``target`` are each a :class:`minqlxtended.Player`, or None for watching no one: free
    flight, or no longer spectating at all.

    Returning :attr:`~minqlxtended.Return.STOP_EVENT` or
    :attr:`~minqlxtended.Return.STOP_ALL` puts the player back on ``previous`` when the
    change came from their own input (the attack and use buttons, ``follow`` and its
    relatives) and ``previous`` can still be followed. A change the game made for them is
    reported after the fact and stands: the followed player leaving or dying out of a
    round, a team change. Use :meth:`minqlxtended.Player.spectate` from the handler to send
    them somewhere else.

    Changes made through :meth:`~minqlxtended.Player.spectate` and
    :attr:`~minqlxtended.Player.spectate_lock` raise nothing. **Gated**.

    """
    name = "spectate_change"
    gated_handler = "spectate_change"
    gated_dispatch_fn = "handle_spectate_change"

    @override
    def dispatch(self, player, previous, target):
        return super().dispatch(player, previous, target)


class PlayerItemsTossDispatcher(EventDispatcher):
    """Event that goes off when a player is about to drop what they carry: their weapon and
    powerups on death, and the same when they disconnect.

    Returning :attr:`~minqlxtended.Return.STOP_EVENT` or
    :attr:`~minqlxtended.Return.STOP_ALL` keeps all of it off the floor, apart from a flag,
    which always drops. ``player.weapon``, ``player.powerups`` and the rest still read as
    they were at the moment of death. **Gated**.

    """
    name = "player_items_toss"
    gated_handler = "player_items_toss"
    gated_dispatch_fn = "handle_player_items_toss"

    @override
    def dispatch(self, player):
        return super().dispatch(player)


class MedalDispatcher(EventDispatcher):
    """Event that goes off when a player earns a medal. ``medal`` is the name the game
    publishes in its stats, such as ``"EXCELLENT"``, ``"IMPRESSIVE"`` or ``"HUMILIATION"``,
    and ``total`` is how many of it the player now has.

    The same moment as the ``PLAYER_MEDAL`` stats event, without needing
    ``zmq_stats_enable``. Can't be cancelled. **Gated**.

    """
    name = "medal"
    gated_handler = "medal"
    gated_dispatch_fn = "handle_medal"

    @override
    def dispatch(self, player, medal, total):
        return super().dispatch(player, medal, total)


class FlagStatusDispatcher(EventDispatcher):
    """Event that goes off when a flag is taken, dropped, or put back on its base.

    ``team`` is whose flag it is, as ``"red"``, ``"blue"`` or ``"free"`` for the neutral
    flag. ``status`` is a :class:`minqlxtended.FlagStatus`. ``player`` is who did it, or
    None when no one did: a dropped flag timing out, or a round resetting them.

    The same moment as the ``FLAG_STATUS`` stats event. Can't be cancelled. **Gated**.

    """
    name = "flag_status"
    gated_handler = "flag_status"
    gated_dispatch_fn = "handle_flag_status"

    @override
    def dispatch(self, team, status, player):
        return super().dispatch(team, status, player)


class RaceStartDispatcher(EventDispatcher):
    """Event that goes off when a player crosses a race start point and their run is about
    to begin. Touching it again mid-run starts over, and raises this again; a player
    standing in the start point does that once a second.

    Returning :attr:`~minqlxtended.Return.STOP_EVENT` or
    :attr:`~minqlxtended.Return.STOP_ALL` keeps the run from starting. **Gated**.

    """
    name = "race_start"
    gated_handler = "race_start"
    gated_dispatch_fn = "handle_race_start"

    @override
    def dispatch(self, player):
        return super().dispatch(player)


class RaceCheckpointDispatcher(EventDispatcher):
    """Event that goes off when a player reaches the next checkpoint of their run.

    ``index`` counts checkpoints from 0. ``time`` is milliseconds since the start, and
    ``delta`` is that against the same checkpoint of their best run, negative when ahead,
    or None when they have no finished run to compare with. Can't be cancelled. **Gated**.

    """
    name = "race_checkpoint"
    gated_handler = "race_checkpoint"
    gated_dispatch_fn = "handle_race_checkpoint"

    @override
    def dispatch(self, player, index, time, delta):
        return super().dispatch(player, index, time, delta)


class RaceFinishDispatcher(EventDispatcher):
    """Event that goes off when a player crosses the finish. ``time`` is the run in
    milliseconds, as the game records it. Can't be cancelled. **Gated**."""
    name = "race_finish"
    gated_handler = "race_finish"
    gated_dispatch_fn = "handle_race_finish"

    @override
    def dispatch(self, player, time):
        return super().dispatch(player, time)


class RaceAbortDispatcher(EventDispatcher):
    """Event that goes off when a run ends without a finish because its player respawned:
    a death, a ``kill``, a team change. A player who leaves mid-run raises nothing.
    Can't be cancelled. **Gated**."""
    name = "race_abort"
    gated_handler = "race_abort"
    gated_dispatch_fn = "handle_race_abort"

    @override
    def dispatch(self, player):
        return super().dispatch(player)


class InputAnomalyDispatcher(EventDispatcher):
    """Event that goes off when what a client sends goes over a limit the stock client keeps to.

    ``kind`` says which:

    * ``"fps"``: more commands a second than ``qlx_maxClientFps`` allows, three seconds
      running. A client sends one command per frame it draws, so ``value`` is its frame rate.
    * ``"time"``: the client's clock gaining on the server's by more than
      ``qlx_maxClientTimeRatio``, three ten-second windows running. ``value`` is the ratio.
    * ``"fov"``: a field of view above ``qlx_maxClientFov``. ``value`` is the fov sent.
    * ``"lag"``: more silences of 250 ms or more in a minute than ``qlx_maxClientStalls``
      allows. ``value`` is the count. The limit is 0, which is off, until you set it: a lag
      switch and a bad link look the same from here.

    ``limit`` is the cvar's value at the time. The event goes off once, and again only after
    the player has spent a minute back under the limit. Nothing is done to the player; what
    happens next is the handler's decision. Bots never raise it. For the numbers at any other
    time see :attr:`minqlxtended.Player.input_stats`. Can't be cancelled. **Gated**."""
    name = "input_anomaly"
    gated_handler = "input_anomaly"
    gated_dispatch_fn = "handle_input_anomaly"

    @override
    def dispatch(self, player, kind, value, limit):
        return super().dispatch(player, kind, value, limit)


class GamePauseDispatcher(EventDispatcher):
    """Event that goes off when the match is paused, by ``pause`` or by a ``timeout``.

    ``player`` is who called it, or None when the server did. ``duration`` is the length of a
    timeout in seconds, and 0 for a pause that lasts until someone ends it.

    A map change or ``map_restart`` ends a pause without ``game_unpause`` going off.
    :attr:`minqlxtended.Game.paused` has the state at any time. Can't be cancelled. **Gated**."""
    name = "game_pause"
    gated_handler = "game_pause"
    gated_dispatch_fn = "handle_game_pause"

    @override
    def dispatch(self, player, duration):
        return super().dispatch(player, duration)


class GameUnpauseDispatcher(EventDispatcher):
    """Event that goes off when a paused match starts moving again: a timeout running out,
    or five seconds after a "timein". Can't be cancelled. **Gated**."""
    name = "game_unpause"
    gated_handler = "game_unpause"
    gated_dispatch_fn = "handle_game_unpause"

    @override
    def dispatch(self):
        return super().dispatch()


class PlayerReadyDispatcher(EventDispatcher):
    """Event that goes off during warmup when a player on a team readies up or takes it back.
    ``ready`` is the new state. ``readyup``, ``allready`` and the duel ready delay all raise it,
    once per player whose state changed. The match starting raises nothing. Can't be cancelled.
    **Gated**."""
    name = "player_ready"
    gated_handler = "player_ready"
    gated_dispatch_fn = "handle_player_ready"

    @override
    def dispatch(self, player, ready):
        return super().dispatch(player, ready)


class OvertimeDispatcher(EventDispatcher):
    """Event that goes off when the clock runs out on a tied match and the game adds
    ``g_overtime`` seconds. ``length`` is how many it added. It goes off again for each further
    overtime. Can't be cancelled. **Gated**."""
    name = "overtime"
    gated_handler = "overtime"
    gated_dispatch_fn = "handle_overtime"

    @override
    def dispatch(self, length):
        return super().dispatch(length)


class RespawnDelayDispatcher(EventDispatcher):
    """Event that goes off when the respawn delay grows. With ``g_suddenDeathRespawn`` set the
    game lengthens it step by step once the time limit has passed, which is the nearest thing
    Quake Live has to sudden death. ``seconds`` is the new delay. Can't be cancelled.
    **Gated**."""
    name = "respawn_delay"
    gated_handler = "respawn_delay"
    gated_dispatch_fn = "handle_respawn_delay"

    @override
    def dispatch(self, seconds):
        return super().dispatch(seconds)


class TeamLockDispatcher(EventDispatcher):
    """Event that goes off when red or blue is locked or unlocked, whoever did it: the
    ``lock`` and ``unlock`` commands, :meth:`Game.lock`, a vote, or the game unlocking the teams
    itself. ``team`` is ``"red"`` or ``"blue"`` and ``locked`` is the new state. Locking both
    at once raises it twice. Can't be cancelled. **Gated**."""
    name = "team_lock"
    gated_handler = "team_lock"
    gated_dispatch_fn = "handle_team_lock"

    @override
    def dispatch(self, team, locked):
        return super().dispatch(team, locked)


class WorkshopDownloadedDispatcher(EventDispatcher):
    """Event that goes off when Steam reports a workshop download as done, whoever asked for
    it. ``item_id`` is the workshop id and ``ok`` is False when the download failed.
    ``result`` is Steam's own result code: 1 for success, 9 for an item that doesn't exist,
    2 for a general failure, 3 for no connection to Steam, 16 for a timeout.

    The engine restarts its filesystem after a download that worked, so the item is mounted
    with no map change. Can't be cancelled. **Gated**."""
    name = "workshop_downloaded"
    gated_handler = "workshop_downloaded"
    gated_dispatch_fn = "handle_workshop_downloaded"

    @override
    def dispatch(self, item_id, ok, result):
        return super().dispatch(item_id, ok, result)


class FrameOverrunDispatcher(EventDispatcher):
    """Event that goes off while server frames are starting late, at most once a second.

    A frame is late when more than twice its length passed since the one before; at
    ``sv_fps`` 125 that is 16 ms. ``late`` is the worst of them in milliseconds past its due
    time, and ``count`` is how many there were in the second. The time is measured from frame
    to frame, so a slow plugin, a slow disk and a busy host all show up here. Nothing is
    measured for a map load. Can't be cancelled. **Gated**."""
    name = "frame_overrun"
    gated_handler = "frame_overrun"
    gated_dispatch_fn = "handle_frame_overrun"

    @override
    def dispatch(self, late, count):
        return super().dispatch(late, count)


class DemoFinishedDispatcher(EventDispatcher):
    """Event that goes off when a server-side demo has been written and closed. Carries a
    client id rather than a :class:`minqlxtended.Player`, since the player may have left. The
    multi-POV recording (``sv_demoMultiPov``) has client id -1."""
    name = "demo_finished"

    @override
    def dispatch(self, client_id, path, size, discarded, failed):
        return super().dispatch(client_id, path, size, discarded, failed)


class DemoFlushedDispatcher(EventDispatcher):
    """Event that goes off when the demo writer has done a :func:`minqlxtended.flush_demo`. The
    first ``size`` bytes of ``path`` are a whole demo you can cut while the player is still
    recorded. ``path`` is None if the flush failed. The multi-POV recording has client id -1."""
    name = "demo_flushed"

    @override
    def dispatch(self, client_id, path, size, failed):
        return super().dispatch(client_id, path, size, failed)


class DemoInputFinishedDispatcher(EventDispatcher):
    """Event that goes off for a segment's ``.ucmd_91`` input file (``sv_demoRecord`` 2 and 3, or
    ``Player.record_demo(ucmd=...)``), straight after that segment's ``demo_finished``. ``demo_path`` is the segment's path as
    ``demo_finished`` had it, and ``dropped`` counts commands that never reached the file.
    Never fires for a discarded segment. The Input Recording wiki page has the format."""
    name = "demo_input_finished"

    @override
    def dispatch(self, client_id, demo_path, path, size, dropped, failed):
        return super().dispatch(client_id, demo_path, path, size, dropped, failed)


class DemoStreamDispatcher(EventDispatcher):
    """Event for the live demo stream's link to the relay coming up or going down. Fires once
    per transition, and only if streaming is configured."""
    name = "demo_stream"

    @override
    def dispatch(self, connected, endpoint, error):
        return super().dispatch(connected, endpoint, error)


EVENT_DISPATCHERS = EventDispatcherManager()
EVENT_DISPATCHERS.add_dispatcher(ConsolePrintDispatcher)
EVENT_DISPATCHERS.add_dispatcher(CommandDispatcher)
EVENT_DISPATCHERS.add_dispatcher(ClientCommandDispatcher)
EVENT_DISPATCHERS.add_dispatcher(ServerCommandDispatcher)
EVENT_DISPATCHERS.add_dispatcher(FrameEventDispatcher)
EVENT_DISPATCHERS.add_dispatcher(SetConfigstringDispatcher)
EVENT_DISPATCHERS.add_dispatcher(ChatEventDispatcher)
EVENT_DISPATCHERS.add_dispatcher(UnloadDispatcher)
EVENT_DISPATCHERS.add_dispatcher(PlayerConnectDispatcher)
EVENT_DISPATCHERS.add_dispatcher(PlayerLoadedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(PlayerDisconnectDispatcher)
EVENT_DISPATCHERS.add_dispatcher(PlayerSpawnDispatcher)
EVENT_DISPATCHERS.add_dispatcher(KamikazeUseDispatcher)
EVENT_DISPATCHERS.add_dispatcher(KamikazeExplodeDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DemoFinishedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DemoFlushedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DemoInputFinishedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DemoStreamDispatcher)
EVENT_DISPATCHERS.add_dispatcher(StatsDispatcher)
EVENT_DISPATCHERS.add_dispatcher(VoteCalledDispatcher)
EVENT_DISPATCHERS.add_dispatcher(VoteStartedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(VoteEndedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(VoteDispatcher)
EVENT_DISPATCHERS.add_dispatcher(GameCountdownDispatcher)
EVENT_DISPATCHERS.add_dispatcher(GameStartDispatcher)
EVENT_DISPATCHERS.add_dispatcher(GameEndDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RoundCountdownDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RoundStartDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RoundEndDispatcher)
EVENT_DISPATCHERS.add_dispatcher(TeamSwitchDispatcher)
EVENT_DISPATCHERS.add_dispatcher(TeamSwitchAttemptDispatcher)
EVENT_DISPATCHERS.add_dispatcher(MapDispatcher)
EVENT_DISPATCHERS.add_dispatcher(NewGameDispatcher)
EVENT_DISPATCHERS.add_dispatcher(KillDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DeathDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DamageDispatcher)
EVENT_DISPATCHERS.add_dispatcher(CvarChangedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(ObjectiveDispatcher)
EVENT_DISPATCHERS.add_dispatcher(WeaponFiredDispatcher)
EVENT_DISPATCHERS.add_dispatcher(UserinfoDispatcher)
EVENT_DISPATCHERS.add_dispatcher(ItemPickupDispatcher)
EVENT_DISPATCHERS.add_dispatcher(ItemTouchDispatcher)
EVENT_DISPATCHERS.add_dispatcher(DamageAppliedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(PlayerThinkDispatcher)
EVENT_DISPATCHERS.add_dispatcher(InactivityWarningDispatcher)
EVENT_DISPATCHERS.add_dispatcher(InactivityKickDispatcher)
EVENT_DISPATCHERS.add_dispatcher(SpectateChangeDispatcher)
EVENT_DISPATCHERS.add_dispatcher(PlayerItemsTossDispatcher)
EVENT_DISPATCHERS.add_dispatcher(MedalDispatcher)
EVENT_DISPATCHERS.add_dispatcher(FlagStatusDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RaceStartDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RaceCheckpointDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RaceFinishDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RaceAbortDispatcher)
EVENT_DISPATCHERS.add_dispatcher(InputAnomalyDispatcher)
EVENT_DISPATCHERS.add_dispatcher(GamePauseDispatcher)
EVENT_DISPATCHERS.add_dispatcher(GameUnpauseDispatcher)
class MapEntitiesDispatcher(EventDispatcher):
    """Event that goes off each time the game loads, before it spawns anything from the map,
    with the map's entities for you to change. A map restart loads the game again, so it goes
    off then too.

    ``entities`` is a list of dicts, one per entity in the map file, keys and values as
    strings: ``{"classname": "weapon_rocketlauncher", "origin": "64 128 24"}``. Change the
    list in place or return a new one, and the game spawns from the result. Remove a dict
    and that entity never exists; append one and it does.

    The first entity must stay the ``worldspawn``. An entity takes at most 64 keys, and its
    keys and values together at most 4096 characters. A result that breaks one of these is
    dropped with a warning and the map loads as it is.

    No entity or player exists yet while this runs, so read cvars such as ``mapname`` and
    ``g_gametype`` and leave the rest alone. Bots follow navigation files built for the
    original map, so they won't go looking for an item you add. **Gated**."""
    name = "map_entities"
    gated_handler = "map_entities"
    gated_dispatch_fn = "handle_map_entities"

    @override
    def dispatch(self, entities):
        return super().dispatch(entities)

    @override
    def handle_return(self, handler, value):
        """A list replaces the entities for the handlers after this one and for the game."""
        if isinstance(value, list):
            self.args = (value,)
            self.return_value = value
        else:
            return super().handle_return(handler, value)


EVENT_DISPATCHERS.add_dispatcher(PlayerReadyDispatcher)
EVENT_DISPATCHERS.add_dispatcher(OvertimeDispatcher)
EVENT_DISPATCHERS.add_dispatcher(RespawnDelayDispatcher)
EVENT_DISPATCHERS.add_dispatcher(TeamLockDispatcher)
EVENT_DISPATCHERS.add_dispatcher(WorkshopDownloadedDispatcher)
EVENT_DISPATCHERS.add_dispatcher(FrameOverrunDispatcher)
EVENT_DISPATCHERS.add_dispatcher(MapEntitiesDispatcher)
