in sab theres a script called "teleportguard". that script was made for people to not get teleported to public servers and lose all their brainrots, but it also served a second purpose, stopping autojoiners.
Autojoiners work through bots going through every server, scanning the map for brainrots of priority, and logging it to servers. Then, script holders can teleport to that server to try and steal the good brainrots, instead of server hopping manually over and over again.
So, when this script released, everyone had to join through the queue, bypassing the guard, but it also had to well, make you wait. So, I made this bypass free for everyone. Let me explain how it works.

# Injection
This program is injection based. It injects to your RobloxBetaPlayer.exe, and changes things as it needs. It also injects to detect joins "hits" as you use an autojoiner.

# The Mechanics
Steal a Brainrot detects their teleports by looking into Roblox's "GameJoinContext". This context tells them everything-- where they joined from, how they joined, and when they did. The thing is, we dont want it to know how we joined. If they see we teleported externally, we would just get kicked. So, our program attaches to Roblox, finds GameJoinContext, and replaces it with an empty table. This way, the teleportguard errors, and defaults it to letting us join. Many people tried to crack the secret, since big autojoiners had the bypass to themselves. They tried deeplinks, 2 instances, and many other ways, but the trick was, well, no trick. It was actually kind of straight forward. Instead of trying to find an external way of bypassing, you just made 1 sneaky internal change, and everything clicked.

There is one drawback however. You cannot disable it. Once changing GameJoinContext to a nil value, its locked there until the Roblox client closes, or the app closes. So, once your in, you cant get out.

# How to Use
The ITP bypass is *very* simple. Boot up the program, click the toggle, and wait for it to inject. There, the change is made, and you can teleport freely. To test, I have also attached a script that creates a button, looks for a server to join through using JobID's (emulating what an autojoiner would use), and teleports you there.
This is made and tested on Volt. Other executors, I have no clue about, and would need to be tested. I believe that it should work on most however? Since I don't think executors would interfere with GameJoinContext. If it doesnt work for you, sorry, wont ever likely. Unless I feel like updating it. The script you can use to test is random_job_button.lua. Use that script, paste into your executor, and put it in autoexec, or just execute manually.




# Message


As people charge more and more money for simple tools like this, I just decided  to make it free and public for everybody. So, if you see someone looking to pay for one, just send this over to them and dont charge them this.
Also, I have made the script public to ensure transparency and show that, this is not a RAT. Don't know why people should be doing that. But I'm not the type of person to do so.

