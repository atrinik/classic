# Copyright 2026 The Atrinik Project
# SPDX-License-Identifier: GPL-2.0-or-later
"""Destroy an object of a connection while it is being triggered."""
import Atrinik

cause = Atrinik.WhoAmI()
member = Atrinik.WhoIsActivator()
mode = Atrinik.GetOptions()
if mode == "destroy_cause":
    cause.Destroy()
elif mode == "destroy_member":
    if member.count != cause.count:
        member.Destroy()
else:
    raise ValueError("Unknown connection test mode: " + mode)
