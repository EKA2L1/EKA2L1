/*
 * Copyright (c) 2019 EKA2L1 Team
 *
 * This file is part of EKA2L1 project
 * (see bentokun.github.com/EKA2L1).
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <kernel/process.h>

#include <algorithm>
#include <string>

namespace eka2l1 {
    // Tracing of the CntModel (contacts database) open chain. CNTSRV is the contacts server, EDbsrv is
    // the DBMS server it talks to, and Search is the process whose plugin ends up dereferencing the
    // model. Their file traffic is what decides where KErrPathNotFound (-12) comes from.
    inline bool is_contact_diag_process(const kernel::process *pr) {
        if (!pr) {
            return false;
        }

        std::string name = pr->name();
        std::transform(name.begin(), name.end(), name.begin(),
            [](unsigned char c) { return static_cast<char>(::tolower(c)); });

        return (name.rfind("cntsrv", 0) == 0) || (name.rfind("edbsrv", 0) == 0)
            || (name.rfind("search", 0) == 0) || (name.rfind("activesearch", 0) == 0);
    }

    // Paths that can only belong to the contacts database story. Used for processes that are not
    // part of the chain themselves, so a stray owner of the database file is still visible.
    inline bool is_contact_diag_path(const std::string &path_utf8) {
        std::string lower = path_utf8;
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](unsigned char c) { return static_cast<char>(::tolower(c)); });

        return (lower.find("10003a73") != std::string::npos) || (lower.find(".cdb") != std::string::npos)
            || (lower.find("cntmodel") != std::string::npos) || (lower.find("contacts") != std::string::npos);
    }

    // The two server processes only. Query operations (stat) are logged for them, since the Search
    // app polls far too many paths for its stat traffic to be readable.
    inline bool is_contact_diag_server_process(const kernel::process *pr) {
        if (!pr) {
            return false;
        }

        std::string name = pr->name();
        std::transform(name.begin(), name.end(), name.begin(),
            [](unsigned char c) { return static_cast<char>(::tolower(c)); });

        return (name.rfind("cntsrv", 0) == 0) || (name.rfind("edbsrv", 0) == 0);
    }
}
