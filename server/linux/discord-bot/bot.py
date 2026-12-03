"""LBPPC's Discord bot: tips in the chat now and then, a live player count, help commands, staff applications and a
staff account lookup. (Releases are announced by the repository's GitHub Action, not by this bot.)

Runs on the server beside Refresh (systemd unit lbppc-discord-bot.service, as the lbppc user). Reads:
  DISCORD_BOT_TOKEN   the bot's token (from /etc/lbppc/discord-bot.env, root-only; systemd passes it in)
  LBPPC_BOT_CONFIG    its settings (default: config.json beside this file): channels, roles, tips, links
  LBPPC_BOT_STATE     what it remembers between restarts (default: state.json beside this file): tips, applications
  LBPPC_REFRESH_API   Refresh's API on this machine (default: http://127.0.0.1:10061/api/v3)

Everything it reads from the servers is public information (Refresh's statistics and public profiles): it has no
key to either server and changes nothing on them.

    python3 bot.py --check     settings and tips checked, the commands listed; nothing connects
"""
import asyncio
import datetime
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
CONFIG_PATH = Path(os.environ.get('LBPPC_BOT_CONFIG', HERE / 'config.json'))
STATE_PATH = Path(os.environ.get('LBPPC_BOT_STATE', HERE / 'state.json'))
REFRESH_API = os.environ.get('LBPPC_REFRESH_API', 'http://127.0.0.1:10061/api/v3')
COLOUR = 0x9BD33C  # the launcher's lime


def load_config():
    """The settings, checked: every tip and promotion's link (when it has one) must be one of the links."""
    config = json.loads(CONFIG_PATH.read_text(encoding='utf-8'))
    config.setdefault('promos_list', [])
    config['tips'].setdefault('promo_every', 2)
    if not config['tips_list'] and not config['promos_list']:
        raise ValueError('no tips and no promotions to post')
    for item in config['tips_list'] + config['promos_list']:
        if item.get('link') and item['link'] not in config['links']:
            raise ValueError(f'"{item["title"]}" links to "{item["link"]}", which isn\'t in links')
    return config


class State:
    """What the bot remembers between restarts: the tip rotation and when people last applied."""

    def __init__(self, path):
        self.path = path
        try:
            self.data = json.loads(path.read_text(encoding='utf-8'))
        except (OSError, ValueError):
            self.data = {}
        self.data.setdefault('next_tip', 0)
        self.data.setdefault('next_promo', 0)
        self.data.setdefault('posts', 0)
        self.data.setdefault('last_tip_at', 0)
        self.data.setdefault('applications', {})

    def save(self):
        tmp = self.path.with_suffix('.tmp')
        tmp.write_text(json.dumps(self.data, indent=1), encoding='utf-8')
        tmp.replace(self.path)


def fetch_json(url, timeout=10):
    request = urllib.request.Request(url, headers={'Accept': 'application/json', 'User-Agent': 'LBPPC-Discord-bot'})
    with urllib.request.urlopen(request, timeout=timeout) as reply:
        return json.loads(reply.read())


async def fetch(url, timeout=10):
    """fetch_json without blocking the bot."""
    return await asyncio.to_thread(fetch_json, url, timeout)


def check_only():
    config = load_config()
    print(f'settings: {CONFIG_PATH}')
    print(f'  channels: {config["channels"]}')
    tips = config['tips']
    need = tips['min_messages_between']
    print(f'  a post every {tips["every_hours"]} h'
          + (f', skipped unless people sent {need} message{"s" if need != 1 else ""} since the last' if need else '')
          + f'; every {tips["promo_every"]}{"nd" if tips["promo_every"] == 2 else "th"} post is a promotion')
    for kind, items in (('promotions', config['promos_list']), ('tips', config['tips_list'])):
        print(f'  {kind}: {len(items)}')
        for item in items:
            print(f'    {item["title"]} -> {config["links"][item["link"]] if item.get("link") else "(no link)"}')
    wanted = (config.get('channel_log') or {}).get('channels', [])
    print(f'  channel log: {", ".join(map(str, wanted)) if wanted else "off"}')
    print('commands: /status /setup /dlc /report /download /guide /apply, and for staff /nextpost /lookup')
    print('settings OK')


def main():
    if '--check' in sys.argv:
        check_only()
        return
    token = os.environ.get('DISCORD_BOT_TOKEN', '').strip()
    if not token:
        sys.exit('No DISCORD_BOT_TOKEN: put the token in /etc/lbppc/discord-bot.env (server/linux/README.md)')

    import discord
    from discord import app_commands
    from discord.ext import tasks

    config = load_config()
    state = State(STATE_PATH)
    intents = discord.Intents.none()
    intents.guilds = True
    intents.guild_messages = True  # to count chat between tips, and the help forum's posts (tickets.py)
    # The help forum's posts as text, for support tickets: needs "Message Content Intent" turned on for the bot in
    # the Discord Developer Portal. support.read_text false in config.json runs without it (tickets with no text).
    intents.message_content = bool((config.get('support') or {}).get('read_text', True))
    client = discord.Client(intents=intents, allowed_mentions=discord.AllowedMentions.none())
    tree = app_commands.CommandTree(client)
    messages_since_tip = {'count': 0}
    command_ids = {}  # name: id once Discord has the commands, for clickable mentions ({/apply} in a post)

    def plain(name):
        """A channel name without emoji or separators: '💬│general' and '┃general' are both 'general'."""
        return ''.join(ch for ch in name.lower() if ch.isascii() and ch.isalnum())

    def channel(guild, key):
        """The channel named in config.json: an exact match first, then one whose name matches once emoji and
        separators are left out of both."""
        name = config['channels'][key]
        exact = discord.utils.get(guild.text_channels, name=name)
        if exact is not None:
            return exact
        return next((c for c in guild.text_channels if plain(c.name) == plain(name)), None)

    def link(key):
        return config['links'][key]

    from tickets import Tickets
    tickets = Tickets(client, config, STATE_PATH.parent / 'tickets', plain, log=lambda text: print(text, flush=True))
    from channel_log import ChannelLog
    channel_log = ChannelLog(client, config, STATE_PATH.parent / 'channels', plain, tickets.is_staff,
                             log=lambda text: print(text, flush=True))
    background = set()  # the channel log's reading task (kept, so it isn't garbage-collected)

    async def logged(what, coroutine):
        """A channel log step that can fail without touching anything else."""
        try:
            await coroutine
        except Exception as error:  # noqa: BLE001
            print(f'Channel log: {what} failed ({error!r})', flush=True)

    def render(text):
        """{/apply} as a clickable /apply once Discord has the commands (as `/apply` before)."""
        for name, command_id in command_ids.items():
            text = text.replace('{/' + name + '}', f'</{name}:{command_id}>')
        while '{/' in text and '}' in text[text.index('{/'):]:
            start = text.index('{/')
            end = text.index('}', start)
            text = text[:start] + '`' + text[start + 1:end] + '`' + text[end + 1:]
        return text

    def embed(title, text, url=None):
        e = discord.Embed(title=title, description=text, colour=COLOUR, url=url)
        return e

    def is_staff(member):
        names = set(config['staff_roles'])
        return isinstance(member, discord.Member) and (
            member.guild_permissions.manage_messages or any(r.name in names for r in member.roles))

    # ---- live player count, in the bot's status ----
    # The statistics page counts every level, so it can take ten seconds or more; if a check fails, the last count
    # stays up rather than the status dropping to nothing.
    last_stats = {'data': None, 'at': 0.0}

    async def statistics(max_age):
        """The level server's statistics, reusing the last answer when it's younger than max_age seconds (the page is
        slow, and asking too often trips its rate limit). None if there's no answer and nothing to fall back on."""
        if last_stats['data'] is not None and time.time() - last_stats['at'] < max_age:
            return last_stats['data']
        try:
            last_stats['data'] = (await fetch(f'{REFRESH_API}/statistics', timeout=45))['data']
            last_stats['at'] = time.time()
        except Exception as error:  # noqa: BLE001
            print(f'statistics: the level server did not answer ({error}); using the last answer', flush=True)
        return last_stats['data']

    @tasks.loop(minutes=5)
    async def status_loop():
        stats = await statistics(max_age=60)
        if stats is None:
            if client.activity is None:
                await client.change_presence(activity=discord.CustomActivity(name='lbppc.com'))
            return
        players = stats.get('currentIngamePlayersCount', 0)
        text = f'{players} player{"s" if players != 1 else ""} online | lbppc.com'
        await client.change_presence(activity=discord.CustomActivity(name=text))

    # ---- tips now and then, only when people are talking ----
    @tasks.loop(minutes=10)
    async def tips_loop():
        every = config['tips']['every_hours'] * 3600
        if time.time() - state.data['last_tip_at'] < every:
            return
        if messages_since_tip['count'] < config['tips']['min_messages_between']:
            return
        # Every promo_every-th post is a promotion (the website, the FAQ, staff applications), the others tips;
        # each list takes turns on its own.
        promos, tips = config['promos_list'], config['tips_list']
        promo_turn = promos and (not tips or state.data['posts'] % config['tips']['promo_every'] == 0)
        items, key = (promos, 'next_promo') if promo_turn else (tips, 'next_tip')
        item = items[state.data[key] % len(items)]
        text = render(item['text'])
        url = link(item['link']) if item.get('link') else None
        for guild in client.guilds:
            target = channel(guild, 'tips')
            if target is not None:
                await target.send(embed=embed(item['title'], f'{text}\n{url}' if url else text, url))
        state.data[key] = (state.data[key] + 1) % len(items)
        state.data['posts'] += 1
        state.data['last_tip_at'] = time.time()
        state.save()
        messages_since_tip['count'] = 0

    @client.event
    async def on_message(message):
        if message.guild is None:
            return
        await logged('a message', channel_log.on_message(message))  # the channels in channel_log (channel_log.py)
        if isinstance(message.channel, discord.Thread):
            await tickets.on_message(message)  # a help forum post's message (staff and bot replies count too)
        if message.author.bot:
            return
        tips_channel = channel(message.guild, 'tips')
        if tips_channel is not None and message.channel.id == tips_channel.id:
            messages_since_tip['count'] += 1

    # ---- support tickets: the help forum's unsolved posts (tickets.py) ----
    @client.event
    async def on_thread_create(thread):
        await tickets.on_thread(thread)

    @client.event
    async def on_thread_update(_before, after):
        await tickets.on_thread(after)  # a solved tag added, renamed, archived

    @client.event
    async def on_raw_message_edit(payload):
        await logged('an edit', channel_log.on_edit(payload))

    @client.event
    async def on_raw_message_delete(payload):
        await logged('a deletion', channel_log.on_delete(payload.channel_id, [payload.message_id]))

    @client.event
    async def on_raw_bulk_message_delete(payload):
        await logged('a deletion', channel_log.on_delete(payload.channel_id, list(payload.message_ids)))

    @tasks.loop(minutes=15)
    async def tickets_loop():
        for guild in client.guilds:
            try:
                await tickets.scan(guild)
            except Exception as error:  # noqa: BLE001 - one bad scan must not stop the next
                print(f'Tickets: scan failed ({error!r})', flush=True)

    # ---- commands ----
    @tree.command(name='status', description='Players online now, and how big the LBPPC server is')
    async def status(interaction: discord.Interaction):
        await interaction.response.defer(thinking=True)  # the statistics page can take ten seconds or more
        stats = await statistics(max_age=120)
        if stats is None:
            await interaction.followup.send('The level server isn\'t answering right now. Try again in a minute.')
            return
        e = embed('LBPPC server', None, link('levels'))
        e.add_field(name='Playing now', value=f'{stats.get("currentIngamePlayersCount", 0):,}')
        e.add_field(name='Games running', value=f'{stats.get("currentRoomCount", 0):,}')
        e.add_field(name='Players', value=f'{stats.get("totalUsers", 0):,}')
        e.add_field(name='Levels', value=f'{stats.get("totalLevels", 0):,}', inline=False)
        await interaction.followup.send(embed=e)

    def help_command(name, description, title, text, key):
        async def command(interaction: discord.Interaction):
            await interaction.response.send_message(embed=embed(title, f'{text}\n{link(key)}', link(key)))
        tree.command(name=name, description=description)(command)

    help_command('setup', 'How to install LBPPC and set up your game', 'Setting up LBPPC',
                 'Install, point it at your game, and play: the guide goes through it step by step.', 'install')
    help_command('dlc', 'How to add your LittleBigPlanet 3 DLC', 'Adding DLC',
                 'Costume packs, level kits and story DLC: where they go and how to check they worked.', 'dlc')
    help_command('report', 'How to report a problem so we can fix it', 'Reporting a problem',
                 'Click **Make a report** in the launcher. It saves a zip on your PC (it sends nothing): post it in '
                 'the help forum with what you were doing when it went wrong.', 'help')
    help_command('download', 'Get the latest LBPPC', 'Download LBPPC',
                 'The newest version and what changed in it.', 'download')
    help_command('guide', 'The full LBPPC guide', 'The LBPPC guide',
                 'Installing, going online, DLC, controls, and what the launcher\'s messages mean.', 'guide')

    def when(value):
        """A Refresh date as a Discord timestamp ("2 days ago", in each reader's own timezone)."""
        try:
            moment = datetime.datetime.fromisoformat(value)
            return f'<t:{int(moment.timestamp())}:R>' if moment.year > 2000 else 'never'
        except (TypeError, ValueError):
            return '?'

    def age_days(value):
        try:
            moment = datetime.datetime.fromisoformat(value)
            if moment.tzinfo is None:
                moment = moment.replace(tzinfo=datetime.timezone.utc)
            return (datetime.datetime.now(datetime.timezone.utc) - moment).total_seconds() / 86400
        except (TypeError, ValueError):
            return None

    NEW_DAYS = 7  # an account younger than this gets flagged on an application

    class Application(discord.ui.Modal):
        def __init__(self, role, username):
            super().__init__(title=f'Apply: {role}')
            self.role = role
            self.username = username
            self.about = discord.ui.TextInput(label='About you', style=discord.TextStyle.paragraph, max_length=800,
                                              placeholder='Who you are, and how long you\'ve played LittleBigPlanet')
            self.timezone = discord.ui.TextInput(label='Timezone, and when you\'re usually around', max_length=100)
            self.experience = discord.ui.TextInput(
                label='Experience' if role != 'Developer' else 'Programming experience (and a GitHub link)',
                style=discord.TextStyle.paragraph, max_length=800)
            self.why = discord.ui.TextInput(label=f'Why {role}?', style=discord.TextStyle.paragraph, max_length=800)
            self.adult = discord.ui.TextInput(label='Are you 16 or older? (yes / no)', max_length=10)
            for item in (self.about, self.timezone, self.experience, self.why, self.adult):
                self.add_item(item)

        async def on_submit(self, interaction: discord.Interaction):
            target = channel(interaction.guild, 'applications')
            if target is None:
                await interaction.response.send_message('Applications aren\'t open right now.', ephemeral=True)
                return
            await interaction.response.defer(ephemeral=True, thinking=True)  # the account lookup can take a moment
            user = interaction.user
            flags = []

            # The in-game account, from the level server's public profile.
            try:
                account = (await fetch(f'{REFRESH_API}/users/name/{urllib.parse.quote(self.username)}'))['data']
            except urllib.error.HTTPError:
                account = None
                flags.append(f'No LBPPC account named **{self.username}**')
            except Exception:  # noqa: BLE001
                account = False  # the server didn't answer: say so, don't flag the applicant for it
            if account:
                if account.get('role') == -127:
                    flags.append('The LBPPC account is **banned or deleted**')
                elif account.get('role', 0) < 0:
                    flags.append('The LBPPC account is **restricted**')
                days = age_days(account.get('joinDate'))
                if days is not None and days < NEW_DAYS:
                    flags.append(f'The LBPPC account is less than {NEW_DAYS} days old')
                joined_game, last_game = age_days(account.get('joinDate')), age_days(account.get('lastLoginDate'))
                if joined_game is not None and last_game is not None and abs(joined_game - last_game) < 1 / 1440:
                    flags.append('The LBPPC account has never played (only signed up)')
                in_game = (f'**{account["username"]}**: joined {when(account.get("joinDate"))}, '
                           f'last in the game {when(account.get("lastLoginDate"))}')
            elif account is None:
                in_game = f'**{self.username}**: no such account'
            else:
                in_game = f'**{self.username}**: the level server didn\'t answer, check with /lookup'

            created = user.created_at
            if (discord.utils.utcnow() - created).days < NEW_DAYS:
                flags.append(f'The Discord account is less than {NEW_DAYS} days old')
            joined_at = getattr(user, 'joined_at', None)
            if self.adult.value.strip().lower() not in ('yes', 'y'):
                flags.append(f'Didn\'t answer yes to 16 or older ("{self.adult.value}")')

            e = embed(f'{self.role} application', None)
            e.set_author(name=f'{user} ({user.id})', icon_url=user.display_avatar.url)
            if flags:
                e.add_field(name='Check first', value='\n'.join(f'- {f}' for f in flags), inline=False)
            e.add_field(name='In-game name', value=in_game, inline=False)
            e.add_field(name='Discord account made',
                        value=f'<t:{int(created.timestamp())}:D> (<t:{int(created.timestamp())}:R>)')
            e.add_field(name='In the server since', value=f'<t:{int(joined_at.timestamp())}:D>' if joined_at else '?')
            e.add_field(name='16 or older', value=self.adult.value)
            e.add_field(name='Timezone', value=self.timezone.value, inline=False)
            e.add_field(name='About', value=self.about.value, inline=False)
            e.add_field(name='Experience', value=self.experience.value, inline=False)
            e.add_field(name='Why', value=self.why.value, inline=False)
            await target.send(embed=e)
            state.data['applications'][str(interaction.user.id)] = time.time()
            state.save()
            await interaction.followup.send('Thanks! Your application went to the team. Someone will reach '
                                            'out if it\'s a fit.', ephemeral=True)

    @tree.command(name='apply', description='Apply to help run LBPPC')
    @app_commands.describe(role='What you\'d like to do', username='Your name in LBPPC (your online name)')
    @app_commands.choices(role=[app_commands.Choice(name=r, value=r) for r in config['applications']['roles']])
    async def apply(interaction: discord.Interaction, role: app_commands.Choice[str],
                    username: app_commands.Range[str, 3, 16]):
        if not all(ch.isascii() and (ch.isalnum() or ch in '-_') for ch in username):
            await interaction.response.send_message('That isn\'t an LBPPC name: names use only letters, numbers, '
                                                    '- and _. Check it in the launcher and try again.', ephemeral=True)
            return
        last = state.data['applications'].get(str(interaction.user.id), 0)
        wait = config['applications']['days_between'] * 86400 - (time.time() - last)
        if wait > 0:
            days = max(1, round(wait / 86400))
            await interaction.response.send_message(f'You applied recently. You can apply again in {days} '
                                                    f'day{"s" if days != 1 else ""}.', ephemeral=True)
            return
        await interaction.response.send_modal(Application(role.value, username))

    @tree.command(name='nextpost', description='Staff: preview the next promotion and tip (only you see it)')
    @app_commands.default_permissions(manage_messages=True)
    async def nextpost(interaction: discord.Interaction):
        if not is_staff(interaction.user):
            await interaction.response.send_message('Staff only.', ephemeral=True)
            return
        embeds = []
        for items, key, kind in ((config['promos_list'], 'next_promo', 'Next promotion'),
                                 (config['tips_list'], 'next_tip', 'Next tip')):
            if items:
                item = items[state.data[key] % len(items)]
                url = link(item['link']) if item.get('link') else None
                text = render(item['text'])
                e = embed(item['title'], f'{text}\n{url}' if url else text, url)
                e.set_footer(text=kind)
                embeds.append(e)
        target = channel(interaction.guild, 'tips')
        wait = config['tips']['every_hours'] * 3600 - (time.time() - state.data['last_tip_at'])
        need = config['tips']['min_messages_between'] - messages_since_tip['count']
        if target is None:
            when = f'Nothing is posted: there is no channel named #{config["channels"]["tips"]}.'
        elif wait > 0 or need > 0:
            parts = []
            if wait > 0:
                parts.append(f'in {int(wait // 3600)} h {int(wait % 3600 // 60)} min at the earliest')
            if need > 0:
                parts.append(f'after {need} more message{"s" if need != 1 else ""} from people in {target.mention}')
            when = 'The next post goes out ' + ' and '.join(parts) + '.'
        else:
            when = f'The next post goes out within 10 minutes, in {target.mention}.'
        n = state.data['posts'] % config['tips']['promo_every']
        kind = 'a promotion' if config['promos_list'] and (not config['tips_list'] or n == 0) else 'a tip'
        await interaction.response.send_message(f'{when} It will be {kind}.', embeds=embeds, ephemeral=True)

    @tree.command(name='tickets', description='Staff: the help forum\'s open tickets (only you see it)')
    @app_commands.default_permissions(manage_messages=True)
    async def tickets_command(interaction: discord.Interaction):
        if not is_staff(interaction.user):
            await interaction.response.send_message('Staff only.', ephemeral=True)
            return
        open_ones = tickets.open_tickets()
        lines = []
        for e in open_ones[:15]:
            replied = 'answered' if e.get('staff_replied') else 'no staff reply yet'
            lines.append(f'**#{e["number"]}** [{e["title"][:60]}]({e["url"]}): {max(0, e["messages"] - 1)} '
                         f'repl{"y" if e["messages"] == 2 else "ies"}, last {e["last_activity"]}, {replied}')
        more = f'\n...and {len(open_ones) - 15} more.' if len(open_ones) > 15 else ''
        e = embed(f'Open tickets: {len(open_ones)}',
                  ('\n'.join(lines) + more) if lines else 'Nothing open. Every help post is solved.')
        e.set_footer(text=f'Solved so far: {tickets.count("solved")}. Add a Solved tag to a post to close it.')
        await interaction.response.send_message(embed=e, ephemeral=True)

    @tree.command(name='lookup', description='Staff: an account on the LBPPC server')
    @app_commands.describe(name='The player\'s online name')
    @app_commands.default_permissions(manage_messages=True)
    async def lookup(interaction: discord.Interaction, name: str):
        if not is_staff(interaction.user):
            await interaction.response.send_message('Staff only.', ephemeral=True)
            return
        try:
            user = (await fetch(f'{REFRESH_API}/users/name/{urllib.parse.quote(name)}'))['data']
        except urllib.error.HTTPError:
            await interaction.response.send_message(f'No account named **{name}**.', ephemeral=True)
            return
        except Exception:  # noqa: BLE001
            await interaction.response.send_message('The level server isn\'t answering right now.', ephemeral=True)
            return
        roles = {127: 'Admin', 96: 'Moderator', 64: 'Curator', 0: 'Player', -1: 'Restricted', -127: 'Banned or deleted'}
        stats = user.get('statistics') or {}
        e = embed(user['username'], (user.get('description') or '')[:300] or None)
        e.add_field(name='Role', value=roles.get(user.get('role'), str(user.get('role'))))
        e.add_field(name='Joined', value=when(user.get('joinDate')))
        e.add_field(name='Last in the game', value=when(user.get('lastLoginDate')))
        e.add_field(name='Levels', value=str(stats.get('publishedLevels', 0)))
        e.add_field(name='Photos', value=str(stats.get('photosTaken', 0)))
        e.set_footer(text=f'Refresh id {user["userId"]}')
        await interaction.response.send_message(embed=e, ephemeral=True)

    @client.event
    async def on_ready():
        for guild in client.guilds:
            tree.copy_global_to(guild=guild)
            for command in await tree.sync(guild=guild):
                command_ids[command.name] = command.id
            missing = [f'#{config["channels"][k]}' for k in config['channels'] if channel(guild, k) is None]
            print(f'Discord: ready in {guild.name}' + (f' (no channel named {", ".join(missing)})' if missing else ''),
                  flush=True)
            if missing:
                # The names to put in config.json's channels, exactly as the bot sees them.
                print(f'Discord: channels the bot can see in {guild.name}: '
                      + ', '.join(c.name for c in guild.text_channels), flush=True)
            forum = tickets.forum(guild)
            print(f'Tickets: help forum {"#" + forum.name if forum else "not found"}; forums: '
                  + (', '.join(tickets.forums_seen(guild)) or 'none'), flush=True)
        for loop in (status_loop, tips_loop, tickets_loop):
            if not loop.is_running():
                loop.start()
        if not background:
            task = asyncio.create_task(logged('reading', channel_log.start(lambda: client.guilds)))
            background.add(task)

    try:
        client.run(token, log_handler=None)
    except discord.errors.PrivilegedIntentsRequired:
        sys.exit('Discord refused to connect: turn on "Message Content Intent" for the bot in the Discord Developer '
                 'Portal (Bot > Privileged Gateway Intents), or set support.read_text to false in config.json.')


if __name__ == '__main__':
    main()
