#pragma once

#include <cstddef>



class EventIdRegister {
public:
    EventIdRegister();

    std::size_t reserve(){
        return nextId++;
    }

private:
    std::size_t nextId;
};